// SPDX-License-Identifier: Apache-2.0
#include "staging_fs.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <memory>
#include <system_error>
#include <utility>

namespace phm::runtime::download::detail {
namespace {

constexpr mode_t kDirectoryMode = 0755;
constexpr mode_t kMetadataMode = 0600;
constexpr auto kTemporaryName = ".tmp";

int entry_error(int parent, const char* name, int error) {
  // Some platforms report ENOTDIR for O_DIRECTORY | O_NOFOLLOW on a link.
  if (error == ENOTDIR) {
    const auto entry = inspect_entry(parent, name);
    if (entry && entry.value() && S_ISLNK((entry.value())->st_mode)) {
      return ELOOP;
    }
  }
  return error;
}

Unexpected<Error> open_error(std::string_view operation, int parent, const char* name, int error) {
  if (error == ENOENT) {
    return make_error(Errc::not_found, std::string{operation} + ": staging entry does not exist");
  }
  return staging_error(operation, entry_error(parent, name, error));
}

Expected<Done> remove_at(int parent, const char* name, int flags) {
  if (retry_interrupted([&] { return ::unlinkat(parent, name, flags); }) == -1 && errno != ENOENT) {
    return staging_error("remove staging entry", errno);
  }
  return sync_fd(parent);
}

Expected<Done> write_all(int fd, std::span<const std::byte> bytes) {
  while (!bytes.empty()) {
    const auto written = write_bytes(fd, bytes);
    if (!written) {
      return Unexpected{written.error()};
    }
    bytes = bytes.subspan(written.value());
  }
  return Done{};
}

struct CloseDirectory {
  void operator()(DIR* dir) const { static_cast<void>(::closedir(dir)); }
};

struct RemovalFrame {
  std::string name;
  StagingFd directory;
  std::vector<std::string> entries;
  std::size_t next_entry = 0;
};

Expected<std::optional<RemovalFrame>> removal_frame(int parent, const std::string& name) {
  const auto entry = inspect_entry(parent, name.c_str());
  if (!entry) {
    return Unexpected{entry.error()};
  }
  if (!entry.value() || !S_ISDIR(entry.value()->st_mode)) {
    return std::optional<RemovalFrame>{};
  }
  auto dir = open_directory(parent, name.c_str(), false);
  if (!dir) {
    return Unexpected{dir.error()};
  }
  const auto here = inspect_fd(dir.value().get());
  const auto above = inspect_fd(parent);
  if (!here || !above) {
    return !here ? Unexpected{here.error()} : Unexpected{above.error()};
  }
  if (here.value().st_dev != above.value().st_dev) {
    return staging_error("remove mounted staging directory", EXDEV);
  }
  auto entries = list_entries(dir.value().get());
  if (!entries) {
    return Unexpected{entries.error()};
  }
  return std::optional{RemovalFrame{
      .name = name, .directory = std::move(dir.value()), .entries = std::move(entries.value())}};
}

Expected<Done> open_or_remove(int parent, const std::string& name,
                              std::vector<RemovalFrame>& stack) {
  auto frame = removal_frame(parent, name);
  if (!frame) {
    return Unexpected{frame.error()};
  }
  auto& candidate = frame.value();
  if (!candidate.has_value()) {
    return remove_entry(parent, name.c_str());
  }
  stack.push_back(std::move(candidate.value()));
  return Done{};
}

}  // namespace

StagingFd::StagingFd(int fd) noexcept : fd_{fd} {}
StagingFd::StagingFd(StagingFd&& other) noexcept : fd_{other.release()} {}
StagingFd& StagingFd::operator=(StagingFd&& other) noexcept {
  const StagingFd previous{std::exchange(fd_, other.release())};
  return *this;
}

StagingFd::~StagingFd() {
  if (fd_ != -1) {
    static_cast<void>(::close(fd_));
  }
}

int StagingFd::get() const noexcept { return fd_; }
int StagingFd::release() noexcept { return std::exchange(fd_, -1); }

Unexpected<Error> staging_error(std::string_view operation, int error) {
  const auto reason = error == ELOOP ? "ELOOP" : std::system_category().message(error);
  return make_error(Errc::io_failed, std::string{operation} + ": " + reason);
}

Expected<Done> sync_fd(int fd) {
  if (retry_interrupted([&] { return ::fsync(fd); }) == -1) {
    return staging_error("sync staging entry", errno);
  }
  return Done{};
}

Expected<StagingFd> open_directory(int parent, const char* name, bool create) {
  if (create && retry_interrupted([&] { return ::mkdirat(parent, name, kDirectoryMode); }) == -1 &&
      errno != EEXIST) {
    return staging_error("create staging directory", errno);
  }
  StagingFd fd{retry_interrupted([&] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX openat without creation.
    return ::openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  })};
  if (fd.get() == -1) {
    return open_error("open staging directory", parent, name, errno);
  }
  // A previous mkdir may have succeeded before its directory sync failed.
  if (create) {
    if (const auto synced = sync_fd(parent); !synced) {
      return Unexpected{synced.error()};
    }
  }
  return fd;
}

Expected<std::optional<struct stat>> inspect_entry(int parent, const char* name) {
  struct stat info{};
  if (retry_interrupted([&] { return ::fstatat(parent, name, &info, AT_SYMLINK_NOFOLLOW); }) ==
      -1) {
    if (errno == ENOENT) {
      return std::optional<struct stat>{};
    }
    return staging_error("inspect staging entry", errno);
  }
  return std::optional{info};
}

Expected<struct stat> inspect_fd(int fd) {
  struct stat info{};
  if (retry_interrupted([&] { return ::fstat(fd, &info); }) == -1) {
    return staging_error("inspect staging descriptor", errno);
  }
  return info;
}

Expected<struct stat> inspect_regular_fd(int fd) {
  const auto info = inspect_fd(fd);
  if (!info) {
    return Unexpected{info.error()};
  }
  if (!S_ISREG(info.value().st_mode) || info.value().st_nlink != 1 || info.value().st_size < 0) {
    return make_error(Errc::io_failed, "staging file must be a singly linked regular file");
  }
  return info.value();
}

Expected<StagingFd> open_regular(int parent, const char* name, int flags, mode_t mode) {
  StagingFd fd{retry_interrupted([&] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX openat with creation mode.
    return ::openat(parent, name, flags | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, mode);
  })};
  if (fd.get() == -1) {
    return open_error("open staging file", parent, name, errno);
  }
  if (const auto info = inspect_regular_fd(fd.get()); !info) {
    return Unexpected{info.error()};
  }
  return fd;
}

Expected<std::vector<std::string>> list_entries(int fd) {
  auto cursor = open_directory(fd, ".", false);
  if (!cursor) {
    return Unexpected{cursor.error()};
  }
  const std::unique_ptr<DIR, CloseDirectory> directory{::fdopendir(cursor.value().get())};
  if (!directory) {
    return staging_error("scan staging directory", errno);
  }
  static_cast<void>(cursor.value().release());
  std::vector<std::string> entries;
  for (;;) {
    errno = 0;
    // This directory stream is private to this scan.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    const auto* entry = ::readdir(directory.get());
    if (entry == nullptr) {
      break;
    }
    const std::string_view name{&entry->d_name[0]};
    if (name != "." && name != "..") {
      entries.emplace_back(name);
    }
  }
  if (errno != 0) {
    return staging_error("scan staging entries", errno);
  }
  return entries;
}

Expected<Done> remove_entry(int parent, const char* name) { return remove_at(parent, name, 0); }

Expected<Done> remove_tree(int parent, const char* name) {
  std::vector<RemovalFrame> stack;
  if (auto root = open_or_remove(parent, name, stack); !root) {
    return root;
  }
  while (!stack.empty()) {
    auto& frame = stack.back();
    if (frame.next_entry < frame.entries.size()) {
      const auto& entry = frame.entries.at(frame.next_entry++);
      if (auto child = open_or_remove(frame.directory.get(), entry, stack); !child) {
        return child;
      }
      continue;
    }
    const auto removed_name = std::move(frame.name);
    stack.pop_back();
    const auto above = stack.empty() ? parent : stack.back().directory.get();
    if (auto removed = remove_at(above, removed_name.c_str(), AT_REMOVEDIR); !removed) {
      return removed;
    }
  }
  return Done{};
}

Expected<std::optional<std::string>> read_text(int parent, const char* name) {
  const auto fd = open_regular(parent, name, O_RDONLY);
  if (!fd) {
    if (fd.error().code == Errc::not_found) {
      return std::optional<std::string>{};
    }
    return Unexpected{fd.error()};
  }
  std::string content;
  std::array<char, 8192> buffer{};
  for (;;) {
    const auto read =
        retry_interrupted([&] { return ::read(fd.value().get(), buffer.data(), buffer.size()); });
    if (read == -1) {
      return staging_error("read staging metadata", errno);
    }
    if (read == 0) {
      return std::optional{std::move(content)};
    }
    content.append(buffer.data(), static_cast<std::size_t>(read));
  }
}

Expected<Done> write_text(int parent, const char* name, std::string_view contents) {
  if (auto removed = remove_entry(parent, kTemporaryName); !removed) {
    return removed;
  }
  auto fd = open_regular(parent, kTemporaryName, O_CREAT | O_EXCL | O_WRONLY, kMetadataMode);
  if (!fd) {
    return Unexpected{fd.error()};
  }
  if (auto written = write_all(fd.value().get(), std::as_bytes(std::span{contents})); !written) {
    return written;
  }
  if (auto synced = sync_fd(fd.value().get()); !synced) {
    return synced;
  }
  if (retry_interrupted([&] { return ::renameat(parent, kTemporaryName, parent, name); }) == -1) {
    return staging_error("publish staging metadata", errno);
  }
  return sync_fd(parent);
}

Expected<std::size_t> write_bytes(int fd, std::span<const std::byte> bytes) {
  constexpr auto kMaximum = static_cast<std::size_t>(std::numeric_limits<ssize_t>::max());
  const auto written = retry_interrupted(
      [&] { return ::write(fd, bytes.data(), std::min(bytes.size(), kMaximum)); });
  if (written <= 0) {
    return staging_error("write staging file", written == 0 ? EIO : errno);
  }
  return static_cast<std::size_t>(written);
}

bool is_safe_component(std::string_view component) {
  return !component.empty() && component != "." && component != ".." &&
         component.find('/') == std::string_view::npos &&
         component.find('\0') == std::string_view::npos;
}

}  // namespace phm::runtime::download::detail
