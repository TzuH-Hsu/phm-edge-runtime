// SPDX-License-Identifier: Apache-2.0
#include "staged_files.hpp"

#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

#include "phm/runtime/verify/manifest_checks.hpp"

namespace phm::runtime::verify {
namespace {

class FileDescriptor {
 public:
  FileDescriptor() = default;
  explicit FileDescriptor(int fd) : fd_{fd} {}
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  FileDescriptor(FileDescriptor&& other) noexcept : fd_{std::exchange(other.fd_, -1)} {}
  FileDescriptor& operator=(FileDescriptor&& other) noexcept {
    if (this != &other) {
      close();
      fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
  }
  ~FileDescriptor() { close(); }

  [[nodiscard]] int get() const { return fd_; }

 private:
  void close() const {
    if (fd_ != -1) {
      static_cast<void>(::close(fd_));
    }
  }

  int fd_ = -1;
};

struct PathCheck {
  bool symlink = false;
  FileDescriptor file;
};

enum class EntryType : std::uint8_t { directory, payload, probe };

template <typename Call>
auto retry_interrupted(Call call) {
  auto result = call();
  while (result == -1 && errno == EINTR) {
    result = call();
  }
  return result;
}

Unexpected<Error> path_error(std::string_view action, int error) {
  return make_error(error == ENOENT ? Errc::not_found : Errc::io_failed,
                    std::string{action} + ": " + std::system_category().message(error));
}

Expected<PathCheck> check_entry(int parent, const std::string& name, EntryType type) {
  struct stat info{};
  const auto inspect = [&] { return ::fstatat(parent, name.c_str(), &info, AT_SYMLINK_NOFOLLOW); };
  if (retry_interrupted(inspect) == -1) {
    return path_error("inspect staged path", errno);
  }
  if (S_ISLNK(info.st_mode)) {
    return PathCheck{.symlink = true, .file = {}};
  }
  if (type == EntryType::probe) {
    return PathCheck{};
  }
  const bool directory = type == EntryType::directory;
  if (directory ? !S_ISDIR(info.st_mode) : !S_ISREG(info.st_mode)) {
    return make_error(Errc::io_failed, "unexpected file type in staged path");
  }
  FileDescriptor fd{retry_interrupted([&] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX openat without creation.
    return ::openat(parent, name.c_str(),
                    O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (directory ? O_DIRECTORY : O_NONBLOCK));
  })};
  if (fd.get() == -1) {
    const int error = errno;
    // A component may have become a symlink between inspection and open.
    if ((error == ENOTDIR || error == ELOOP) && retry_interrupted(inspect) == 0 &&
        S_ISLNK(info.st_mode)) {
      return PathCheck{.symlink = true, .file = {}};
    }
    return path_error("open staged path", error);
  }
  return PathCheck{.file = std::move(fd)};
}

Expected<PathCheck> walk_staged_path(const std::filesystem::path& files_dir, std::string_view path,
                                     EntryType leaf_type) {
  // A trailing slash or dot can make the kernel follow a symlink before
  // applying O_NOFOLLOW to the final directory entry.
  auto root = files_dir;
  while (root.has_relative_path() && root.has_parent_path() &&
         (!root.has_filename() || root.filename() == ".")) {
    root = root.parent_path();
  }
  if (root.native().find('\0') != std::string::npos) {
    return make_error(Errc::io_failed, "invalid staging directory path");
  }

  auto parent = check_entry(AT_FDCWD, root.native(), EntryType::directory);
  while (parent && !parent.value().symlink) {
    const auto separator = path.find('/');
    if (separator == std::string_view::npos) {
      return check_entry(parent.value().file.get(), std::string{path}, leaf_type);
    }
    parent = check_entry(parent.value().file.get(), std::string{path.substr(0, separator)},
                         EntryType::directory);
    path.remove_prefix(separator + 1);
  }
  return parent;
}

Expected<bool> hash_matches(int fd, const ManifestFile& file) {
  struct stat info{};
  if (retry_interrupted([&] { return ::fstat(fd, &info); }) == -1) {
    return path_error("inspect open payload", errno);
  }
  if (!S_ISREG(info.st_mode)) {
    return make_error(Errc::io_failed, "staged payload is not a regular file");
  }

  const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest{EVP_MD_CTX_new(),
                                                                       &EVP_MD_CTX_free};
  if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
    return make_error(Errc::io_failed, "initialise payload SHA-256");
  }
  off_t offset = 0;
  constexpr std::size_t kChunkSize = std::size_t{64} * 1024U;
  std::array<std::byte, kChunkSize> buffer{};
  for (;;) {
    const auto bytes =
        retry_interrupted([&] { return ::pread(fd, buffer.data(), buffer.size(), offset); });
    if (bytes == -1) {
      return path_error("read staged payload", errno);
    }
    if (bytes == 0) {
      break;
    }
    offset += bytes;
    if (file.size && std::cmp_greater(offset, *file.size)) {
      return false;
    }
    if (EVP_DigestUpdate(digest.get(), buffer.data(), static_cast<std::size_t>(bytes)) != 1) {
      return make_error(Errc::io_failed, "update payload SHA-256");
    }
  }
  if (file.size && std::cmp_not_equal(offset, *file.size)) {
    return false;
  }

  std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
  unsigned int length = 0;
  if (EVP_DigestFinal_ex(digest.get(), hash.data(), &length) != 1 || length != hash.size()) {
    return make_error(Errc::io_failed, "finish payload SHA-256");
  }
  constexpr std::string_view kHex = "0123456789abcdef";
  std::string encoded;
  encoded.reserve(2 * hash.size());
  for (const auto byte : hash) {
    encoded.push_back(kHex.at(byte >> 4U));
    encoded.push_back(kHex.at(byte & 0x0fU));
  }
  return encoded == file.sha256;
}

Expected<CheckOutcome> check_open_payload(const ManifestFile& entry, std::string path, int fd,
                                          PayloadAttempt attempt) {
  const auto matches = hash_matches(fd, entry);
  if (!matches) {
    return Unexpected{matches.error()};
  }
  if (matches.value()) {
    return CheckOutcome::pass();
  }
  if (attempt == PayloadAttempt::clean_refetch) {
    return CheckOutcome::reject(ResultCode::rejected_hash, "staged payload mismatch",
                                std::move(path));
  }
  return CheckOutcome::fetch_again(std::move(path));
}

}  // namespace

Expected<bool> listed_path_has_symlink(const std::filesystem::path& files_dir,
                                       std::string_view normalised_path) {
  const auto result = walk_staged_path(files_dir, normalised_path, EntryType::probe);
  if (!result) {
    if (result.error().code == Errc::not_found) {
      return false;
    }
    return Unexpected{result.error()};
  }
  return result.value().symlink;
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static) - checker API.
Expected<CheckOutcome> ManifestChecker::check_staged_file(const ManifestFile& entry, int fd,
                                                          PayloadAttempt attempt) const {
  auto path = normalise_listed_path(entry.path);
  if (!path) {
    return CheckOutcome::reject(ResultCode::rejected_manifest, "invalid listed path", entry.path);
  }
  return check_open_payload(entry, std::move(*path), fd, attempt);
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static) - checker API.
Expected<CheckOutcome> ManifestChecker::check_staged_files(
    const Manifest& manifest, const std::filesystem::path& files_dir,
    const std::set<std::string>& refetched) const {
  const bool model = std::holds_alternative<ModelFields>(manifest.fields);
  for (const auto& file : manifest.files) {
    auto path = normalise_listed_path(file.path);
    if (!path || (model && *path != file.path)) {
      return CheckOutcome::reject(ResultCode::rejected_manifest, "invalid listed path", file.path);
    }
    const auto opened = walk_staged_path(files_dir, *path, EntryType::payload);
    if (!opened) {
      return Unexpected{opened.error()};
    }
    if (opened.value().symlink) {
      return CheckOutcome::reject(ResultCode::rejected_manifest, "symlink in staged path",
                                  file.path);
    }
    const auto attempt =
        refetched.contains(*path) ? PayloadAttempt::clean_refetch : PayloadAttempt::initial;
    auto result = check_open_payload(file, std::move(*path), opened.value().file.get(), attempt);
    if (!result || result.value().status != CheckStatus::passed) {
      return result;
    }
  }
  return CheckOutcome::pass();
}

}  // namespace phm::runtime::verify
