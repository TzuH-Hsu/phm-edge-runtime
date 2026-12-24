// SPDX-License-Identifier: Apache-2.0
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <phm/runtime/state/state_store.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace phm::runtime::state {
namespace {

Unexpected<Error> io_error(std::string_view operation, int error) {
  return make_error(Errc::io_failed,
                    std::string{operation} + ": " + std::system_category().message(error));
}

template <typename Call>
auto retry_interrupted(Call call) {
  auto result = call();
  while (result == -1 && errno == EINTR) {
    result = call();
  }
  return result;
}

class FileDescriptor {
 public:
  explicit FileDescriptor(int fd) : fd_{fd} {}
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  FileDescriptor(FileDescriptor&&) = delete;
  FileDescriptor& operator=(FileDescriptor&&) = delete;
  ~FileDescriptor() {
    if (fd_ != -1) {
      static_cast<void>(::close(fd_));
    }
  }

  [[nodiscard]] int get() const { return fd_; }
  [[nodiscard]] int release() { return std::exchange(fd_, -1); }

 private:
  int fd_;
};

Expected<Done> sync_path(const std::filesystem::path& path, int flags) {
  const FileDescriptor fd{retry_interrupted([&] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open without creation.
    return ::open(path.c_str(), O_RDONLY | O_CLOEXEC | flags);
  })};
  if (fd.get() == -1) {
    return io_error("open for fsync", errno);
  }
  if (retry_interrupted([&] { return ::fsync(fd.get()); }) == -1) {
    return io_error("fsync", errno);
  }
  return Done{};
}

class PosixFileOps final : public FileOps {
 public:
  Expected<std::optional<std::string>> read_file(const std::filesystem::path& path) override {
    const FileDescriptor fd{retry_interrupted([&] {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open without creation.
      return ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    })};
    if (fd.get() == -1) {
      const int error = errno;
      if (error == ENOENT) {
        return std::optional<std::string>{};
      }
      return io_error("open for read", error);
    }
    struct stat status{};
    if (retry_interrupted([&] { return ::fstat(fd.get(), &status); }) == -1) {
      return io_error("inspect state file", errno);
    }
    if (!S_ISREG(status.st_mode)) {
      return make_error(Errc::io_failed, "state path is not a regular file");
    }

    std::string content;
    std::array<char, 8192> buffer{};
    for (;;) {
      const auto bytes =
          retry_interrupted([&] { return ::read(fd.get(), buffer.data(), buffer.size()); });
      if (bytes == -1) {
        return io_error("read", errno);
      }
      if (bytes == 0) {
        return std::optional{std::move(content)};
      }
      content.append(buffer.data(), static_cast<std::size_t>(bytes));
    }
  }

  Expected<Done> write_file(const std::filesystem::path& path, std::string_view content) override {
    constexpr mode_t kStateMode = 0644;
    FileDescriptor fd{retry_interrupted([&] {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open with creation mode.
      return ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC,
                    kStateMode);
    })};
    if (fd.get() == -1) {
      return io_error("open temporary file", errno);
    }
    // The committed file must remain readable by applications even under a restrictive umask.
    if (retry_interrupted([&] { return ::fchmod(fd.get(), kStateMode); }) == -1) {
      return io_error("set state file mode", errno);
    }

    constexpr auto kMaxWrite = static_cast<std::size_t>(std::numeric_limits<ssize_t>::max());
    while (!content.empty()) {
      const auto bytes = retry_interrupted(
          [&] { return ::write(fd.get(), content.data(), std::min(content.size(), kMaxWrite)); });
      if (bytes == -1) {
        return io_error("write temporary file", errno);
      }
      if (bytes == 0) {
        return make_error(Errc::io_failed, "write made no progress");
      }
      content.remove_prefix(static_cast<std::size_t>(bytes));
    }
    // A failed close can report an earlier write error. Never retry close.
    if (::close(fd.release()) == -1) {
      return io_error("close temporary file", errno);
    }
    return Done{};
  }

  Expected<Done> fsync_file(const std::filesystem::path& path) override {
    return sync_path(path, O_NOFOLLOW | O_NONBLOCK);
  }

  Expected<Done> rename_file(const std::filesystem::path& from,
                             const std::filesystem::path& to) override {
    if (::rename(from.c_str(), to.c_str()) == -1) {
      return io_error("rename state file", errno);
    }
    return Done{};
  }

  Expected<Done> fsync_directory(const std::filesystem::path& dir) override {
    return sync_path(dir, O_DIRECTORY);
  }

  Expected<Done> remove_if_exists(const std::filesystem::path& path) override {
    if (::unlink(path.c_str()) == -1 && errno != ENOENT) {
      return io_error("remove leftover state file", errno);
    }
    return Done{};
  }
};

}  // namespace

std::unique_ptr<FileOps> make_posix_file_ops() { return std::make_unique<PosixFileOps>(); }

}  // namespace phm::runtime::state
