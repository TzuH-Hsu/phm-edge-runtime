// SPDX-License-Identifier: Apache-2.0
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "phm/runtime/channel/directory_channel.hpp"
#include "posix/file_descriptor.hpp"

namespace phm::runtime::channel {
namespace {

// Applications read packages under other accounts.
constexpr mode_t kFileMode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;

Unexpected<Error> io_error(std::string_view operation, const std::filesystem::path& path,
                           int error) {
  return make_error(Errc::io_failed, std::string{operation} + " " + path.string() + ": " +
                                         std::system_category().message(error));
}

class PosixLinkOps final : public LinkOps {
 public:
  Expected<Done> copy_file(const std::filesystem::path& from,
                           const std::filesystem::path& to) override {
    std::error_code error;
    if (std::filesystem::copy_file(from, to, error); error) {
      return io_error("copy to", to, error.value());
    }
    const posix::FileDescriptor fd{posix::retry_interrupted([&] {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open without creation.
      return ::open(to.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    })};
    if (fd.get() == -1) {
      return io_error("open", to, errno);
    }
    if (posix::retry_interrupted([&] { return ::fchmod(fd.get(), kFileMode); }) == -1) {
      return io_error("set mode of", to, errno);
    }
    if (posix::retry_interrupted([&] { return ::fsync(fd.get()); }) == -1) {
      return io_error("sync", to, errno);
    }
    return Done{};
  }

  Expected<Done> create_symlink(const std::filesystem::path& target,
                                const std::filesystem::path& link) override {
    if (::symlink(target.c_str(), link.c_str()) == -1) {
      return io_error("create link", link, errno);
    }
    return Done{};
  }

  Expected<Done> rename(const std::filesystem::path& from,
                        const std::filesystem::path& to) override {
    if (::rename(from.c_str(), to.c_str()) == -1) {
      return io_error("rename to", to, errno);
    }
    return Done{};
  }

  Expected<Done> sync_directory(const std::filesystem::path& dir) override {
    const posix::FileDescriptor fd{posix::retry_interrupted([&] {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open without creation.
      return ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    })};
    if (fd.get() == -1) {
      return io_error("open directory", dir, errno);
    }
    if (posix::retry_interrupted([&] { return ::fsync(fd.get()); }) == -1) {
      return io_error("sync directory", dir, errno);
    }
    return Done{};
  }
};

}  // namespace

std::unique_ptr<LinkOps> make_posix_link_ops() { return std::make_unique<PosixLinkOps>(); }

}  // namespace phm::runtime::channel
