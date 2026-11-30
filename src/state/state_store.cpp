// SPDX-License-Identifier: Apache-2.0
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <phm/runtime/state/state_store.hpp>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace phm::runtime::state {
namespace {

using namespace std::chrono_literals;

std::filesystem::path companion_path(const std::filesystem::path& path, std::string_view suffix) {
  auto companion = path;
  companion += suffix;
  return companion;
}

Unexpected<Error> lock_error(std::string_view operation, int error) {
  return make_error(Errc::io_failed,
                    std::string{operation} + ": " + std::system_category().message(error));
}

Expected<std::optional<StateDocument>> read_document(FileOps& ops,
                                                     const std::filesystem::path& path) {
  const auto content = ops.read_file(path);
  if (!content) {
    return Unexpected<Error>{content.error()};
  }
  if (!content.value()) {
    return std::optional<StateDocument>{};
  }
  auto decoded = decode_state_document(*content.value());
  if (!decoded) {
    return Unexpected<Error>{decoded.error()};
  }
  return std::optional{std::move(decoded).value()};
}

Expected<StateDocument> add_shipped_channels(const StateDocument& current,
                                             const StateStoreOptions& options, FileOps& ops) {
  const auto content = ops.read_file(options.shipped_versions_file);
  if (!content) {
    return Unexpected<Error>{content.error()};
  }
  if (!content.value()) {
    return make_error(Errc::not_found, "shipped versions file not found");
  }
  const auto shipped = decode_shipped_versions(*content.value());
  if (!shipped) {
    return Unexpected<Error>{shipped.error()};
  }

  auto next = current;
  for (const auto& channel : options.channels) {
    if (next.channels.contains(channel.name)) {
      continue;
    }
    const auto version = shipped.value().channels.find(channel.name);
    if (version == shipped.value().channels.end()) {
      return make_error(Errc::parse_failed, "missing shipped version for channel " + channel.name);
    }

    ChannelRecord record;
    record.kind = channel.kind;
    record.current = version->second;
    record.safe = version->second;
    record.version_floor = version->second;
    next.channels.emplace(channel.name, std::move(record));
    next.last_all_safe.insert_or_assign(channel.name, version->second);
  }
  return next;
}

Expected<Done> sync_parent(FileOps& ops, const std::filesystem::path& path) {
  const auto parent = path.parent_path();
  return ops.fsync_directory(parent.empty() ? std::filesystem::path{"."} : parent);
}

Expected<Done> replace_document(FileOps& ops, const std::filesystem::path& path,
                                std::string_view content) {
  const auto temp = companion_path(path, ".tmp");
  if (auto result = ops.write_file(temp, content); !result) {
    return result;
  }
  if (auto result = ops.fsync_file(temp); !result) {
    return result;
  }
  return ops.rename_file(temp, path);
}

Expected<StateDocument> commit(FileOps& ops, const std::filesystem::path& path, const Clock& clock,
                               std::uint64_t revision, StateDocument next,
                               std::optional<StateDocument>& visible_candidate) {
  if (revision == std::numeric_limits<std::uint64_t>::max()) {
    return make_error(Errc::io_failed, "state file revision cannot be incremented");
  }
  next.revision = revision + 1;
  next.written_at = clock.wall_now();
  const auto content = encode_state_document(next);
  auto persisted = decode_state_document(content);
  if (!persisted) {
    return make_error(Errc::io_failed, "cannot persist state file: " + persisted.error().message);
  }
  if (const auto written = replace_document(ops, path, content); !written) {
    return Unexpected<Error>{written.error()};
  }
  auto& candidate = visible_candidate.emplace(std::move(persisted).value());
  if (const auto synced = sync_parent(ops, path); !synced) {
    return Unexpected<Error>{synced.error()};
  }
  auto durable = std::move(candidate);
  visible_candidate.reset();
  return durable;
}

}  // namespace

StateFileLock::StateFileLock(int fd) noexcept : fd_{fd} {}

Expected<StateFileLock> StateFileLock::acquire(const std::filesystem::path& state_file,
                                               std::chrono::milliseconds timeout) {
  const auto path = companion_path(state_file, ".lock");
  const auto open_lock = [&path] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open with creation mode.
    return ::open(path.c_str(), O_RDONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
  };
  int fd = open_lock();
  while (fd == -1 && errno == EINTR) {
    fd = open_lock();
  }
  if (fd == -1) {
    return lock_error("open state lock", errno);
  }
  StateFileLock lock{fd};
  const auto started = std::chrono::steady_clock::now();
  while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
    const int error = errno;
    if (error != EWOULDBLOCK && error != EINTR) {
      return lock_error("flock state lock", error);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    if (elapsed >= timeout) {
      return make_error(Errc::busy, "state file lock is busy");
    }
    if (error == EWOULDBLOCK) {
      std::this_thread::sleep_for(std::min(50ms, timeout - elapsed));
    }
  }
  return lock;
}

StateFileLock::StateFileLock(StateFileLock&& other) noexcept : fd_{std::exchange(other.fd_, -1)} {}

StateFileLock& StateFileLock::operator=(StateFileLock&& other) noexcept {
  if (this != &other) {
    const StateFileLock previous{std::exchange(fd_, std::exchange(other.fd_, -1))};
  }
  return *this;
}

StateFileLock::~StateFileLock() {
  if (fd_ != -1) {
    // Closing the descriptor releases the exclusive flock.
    static_cast<void>(::close(fd_));
  }
}

struct StateStore::Impl {
  StateStoreOptions options;
  std::reference_wrapper<const Clock> clock;
  std::unique_ptr<FileOps> file_ops;
  StateDocument document;
};

StateStore::StateStore(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}

StateStore::~StateStore() = default;

Expected<std::unique_ptr<StateStore>> StateStore::open(StateStoreOptions options,
                                                       const Clock& clock,
                                                       std::unique_ptr<FileOps> file_ops) try {
  if (!file_ops) {
    return make_error(Errc::io_failed, "state file operations are unavailable");
  }
  const auto lock = StateFileLock::acquire(options.state_file, options.lock_timeout);
  if (!lock) {
    return Unexpected<Error>{lock.error()};
  }
  if (const auto removed = file_ops->remove_if_exists(companion_path(options.state_file, ".tmp"));
      !removed) {
    return Unexpected<Error>{removed.error()};
  }
  auto existing = read_document(*file_ops, options.state_file);
  if (!existing) {
    return Unexpected<Error>{existing.error()};
  }

  const bool initializing = !existing.value().has_value();
  auto document = std::move(existing).value().value_or(StateDocument{});
  if (initializing || std::ranges::any_of(options.channels, [&document](const auto& channel) {
        return !document.channels.contains(channel.name);
      })) {
    auto seeded = add_shipped_channels(document, options, *file_ops);
    if (!seeded) {
      return Unexpected<Error>{seeded.error()};
    }
    std::optional<StateDocument> visible_candidate;
    auto committed = commit(*file_ops, options.state_file, clock, document.revision,
                            std::move(seeded).value(), visible_candidate);
    if (!committed) {
      return Unexpected<Error>{committed.error()};
    }
    document = std::move(committed).value();
  } else if (const auto synced = sync_parent(*file_ops, options.state_file); !synced) {
    // A previous writer may have stopped after rename but before syncing the directory.
    return Unexpected<Error>{synced.error()};
  }

  auto impl = std::make_unique<Impl>(Impl{.options = std::move(options),
                                          .clock = clock,
                                          .file_ops = std::move(file_ops),
                                          .document = std::move(document)});
  // The private constructor cannot be called by make_unique.
  return std::unique_ptr<StateStore>{new StateStore{std::move(impl)}};
} catch (const std::bad_alloc&) {
  throw;
} catch (...) {
  return make_error(Errc::io_failed, "could not open state store");
}

const StateDocument& StateStore::document() const noexcept { return impl_->document; }

Expected<StateDocument> StateStore::update(const Change& change) {
  std::optional<StateDocument> visible_candidate;
  return update(change, visible_candidate);
}

Expected<StateDocument> StateStore::update(const Change& change,
                                           std::optional<StateDocument>& visible_candidate) try {
  const auto& path = impl_->options.state_file;
  const auto lock = StateFileLock::acquire(path, impl_->options.lock_timeout);
  if (!lock) {
    return Unexpected<Error>{lock.error()};
  }

  auto& ops = *impl_->file_ops;
  auto current = read_document(ops, path);
  if (!current) {
    return make_error(Errc::io_failed, "could not reread state file: " + current.error().message);
  }
  auto on_disk = std::move(current).value();
  if (!on_disk) {
    return make_error(Errc::io_failed, "state file disappeared");
  }
  impl_->document = *std::move(on_disk);
  if (visible_candidate) {
    auto& candidate = *visible_candidate;
    if (candidate != impl_->document) {
      visible_candidate.reset();
      return make_error(Errc::busy, "state commit candidate was superseded");
    }
    if (const auto synced = sync_parent(ops, path); !synced) {
      return Unexpected<Error>{synced.error()};
    }
    auto durable = std::move(candidate);
    visible_candidate.reset();
    return durable;
  }

  auto next = change(impl_->document);
  if (!next) {
    return next;
  }
  if (next.value().format_version != impl_->document.format_version) {
    return make_error(Errc::io_failed, "state change must preserve format_version");
  }
  if (next.value() == impl_->document) {
    // A retry must establish durability even when the requested change is already visible.
    if (const auto synced = sync_parent(ops, path); !synced) {
      return Unexpected<Error>{synced.error()};
    }
    return next;
  }

  auto committed = commit(ops, path, impl_->clock.get(), impl_->document.revision,
                          std::move(next).value(), visible_candidate);
  if (committed) {
    impl_->document = committed.value();
  }
  return committed;
} catch (const std::bad_alloc&) {
  throw;
} catch (...) {
  return make_error(Errc::io_failed, "could not update state store");
}

}  // namespace phm::runtime::state
