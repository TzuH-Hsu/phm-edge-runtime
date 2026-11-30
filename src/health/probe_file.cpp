// SPDX-License-Identifier: Apache-2.0
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <filesystem>
#include <phm/runtime/health/probe_file.hpp>
#include <string>
#include <utility>

namespace phm::runtime::health {
namespace {

template <typename SystemCall>
auto retry_interrupted(SystemCall call) {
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

 private:
  int fd_;
};

Expected<std::string> read_text(const std::filesystem::path& path) {
  if (path.native().find('\0') != std::filesystem::path::string_type::npos) {
    return make_error(Errc::io_failed, "invalid probe path");
  }
  const FileDescriptor fd{retry_interrupted([&path] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open without creation.
    return ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  })};
  if (fd.get() == -1) {
    if (errno == ENOENT) {
      return make_error(Errc::not_found, "probe file not found");
    }
    return make_error(Errc::io_failed, "cannot open probe file");
  }
  struct stat status{};
  if (retry_interrupted([&] { return ::fstat(fd.get(), &status); }) == -1 ||
      !S_ISREG(status.st_mode)) {
    return make_error(Errc::io_failed, "probe path is not a readable regular file");
  }

  std::array<char, 8192> buffer{};
  std::string text;
  for (;;) {
    const auto count =
        retry_interrupted([&] { return ::read(fd.get(), buffer.data(), buffer.size()); });
    if (count == -1) {
      return make_error(Errc::io_failed, "cannot read probe file");
    }
    if (count == 0) {
      return text;
    }
    const auto bytes = static_cast<std::size_t>(count);
    if (bytes > kMaxProbeFileBytes - text.size()) {
      return make_error(Errc::parse_failed, "probe exceeds size limit");
    }
    text.append(buffer.data(), bytes);
  }
}

}  // namespace

ProbeFile::ProbeFile(std::filesystem::path probe_file) : probe_file_{std::move(probe_file)} {}

Expected<ProbeData> ProbeFile::read_probe() {
  const auto text = read_text(probe_file_);
  auto parsed = text ? parse_probe_data(text.value()) : Unexpected<Error>{text.error()};
  if (!parsed) {
    return make_error(parsed.error().code, probe_file_.string() + ": " + parsed.error().message);
  }
  return parsed;
}

}  // namespace phm::runtime::health
