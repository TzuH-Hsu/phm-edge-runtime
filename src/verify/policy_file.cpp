// SPDX-License-Identifier: Apache-2.0
#include "verify/policy_file.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace phm::runtime::verify::detail {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr mode_t kPrivate = 0600;

class File {
 public:
  explicit File(int fd) : fd_(fd) {}
  ~File() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }

  File(const File&) = delete;
  File& operator=(const File&) = delete;
  File(File&&) = delete;
  File& operator=(File&&) = delete;

  [[nodiscard]] int get() const { return fd_; }
  [[nodiscard]] bool valid() const { return fd_ >= 0; }

 private:
  int fd_;
};

int open_file(int directory, const char* name, int flags, mode_t mode = 0) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX openat mode argument.
  return ::openat(directory, name, flags, mode);
}

Unexpected<Error> policy_error(Errc code, const fs::path& path, std::string_view message) {
  return make_error(code, path.string() + ": " + std::string(message));
}

Unexpected<Error> io_error(const fs::path& path, std::string_view operation, int error = errno) {
  return policy_error(
      error == ENOENT ? Errc::not_found : Errc::io_failed, path,
      std::string(operation) + ": " + std::error_code(error, std::generic_category()).message());
}

bool protected_file(int fd) {
  struct stat info{};
  constexpr mode_t kOtherAccess = 0077;
  return ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == ::geteuid() &&
         info.st_nlink == 1 && (info.st_mode & kOtherAccess) == 0;
}

bool protected_directory(int fd) {
  struct stat info{};
  constexpr mode_t kOtherWrite = 0022;
  return ::fstat(fd, &info) == 0 && info.st_uid == ::geteuid() && (info.st_mode & kOtherWrite) == 0;
}

bool lowercase_hex(std::string_view value) {
  return std::ranges::all_of(value, [](char digit) {
    return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
  });
}

bool valid_serial(const Json& value) {
  const auto* text = value.get_ptr<const std::string*>();
  return text != nullptr && !text->empty() && text->front() != '0' && lowercase_hex(*text);
}

bool read_revocations(const Json& list, DenyPolicy& policy) {
  if (!list.is_array()) {
    return false;
  }
  for (const auto& entry : list) {
    if (!entry.is_object() || entry.size() != 2 || !entry.contains("issuer_spki_sha256") ||
        !entry.contains("serial")) {
      return false;
    }
    const auto* issuer = entry.at("issuer_spki_sha256").get_ptr<const std::string*>();
    if (issuer == nullptr || !valid_spki(*issuer) || !valid_serial(entry.at("serial")) ||
        !policy.revoked_certificates
             .insert(
                 {.issuer_spki_sha256 = *issuer, .serial = entry.at("serial").get<std::string>()})
             .second) {
      return false;
    }
  }
  return true;
}

bool read_retirements(const Json& list, DenyPolicy& policy) {
  if (!list.is_array()) {
    return false;
  }
  for (const auto& entry : list) {
    const auto* id = entry.get_ptr<const std::string*>();
    if (id == nullptr || !valid_spki(*id) || !policy.retired_root_spki_sha256.insert(*id).second) {
      return false;
    }
  }
  return true;
}

Json parse_unique_object(std::string_view text) {
  constexpr std::string_view kBom = "\xef\xbb\xbf";
  if (text.starts_with(kBom) || text.find('\0') != std::string_view::npos) {
    return nullptr;
  }
  bool duplicate = false;
  std::vector<std::set<std::string>> keys;
  const auto callback = [&](int /*depth*/, Json::parse_event_t event, Json& value) {
    switch (event) {
      case Json::parse_event_t::object_start:
        keys.emplace_back();
        break;
      case Json::parse_event_t::key:
        duplicate |= !keys.back().insert(value.get<std::string>()).second;
        break;
      case Json::parse_event_t::object_end:
        keys.pop_back();
        break;
      default:
        break;
    }
    return true;
  };
  auto object = Json::parse(text, callback, false);
  return duplicate ? Json(nullptr) : object;
}

Expected<DenyPolicy> parse_policy(std::string_view text, const fs::path& path) {
  const auto object = parse_unique_object(text);
  if (!object.is_object() || !object.contains("format_version") ||
      !object.at("format_version").is_number_integer()) {
    return policy_error(Errc::parse_failed, path, "invalid policy JSON or format version");
  }
  if (object.at("format_version") != 1) {
    return policy_error(Errc::unsupported_format, path, "unsupported policy format version");
  }
  DenyPolicy policy;
  if (object.size() != 3 || !object.contains("revoked_certificates") ||
      !object.contains("retired_root_spki_sha256") ||
      !read_revocations(object.at("revoked_certificates"), policy) ||
      !read_retirements(object.at("retired_root_spki_sha256"), policy)) {
    return policy_error(Errc::parse_failed, path, "invalid policy fields");
  }
  return policy;
}

std::string serialize_policy(const DenyPolicy& policy) {
  auto revoked = Json::array();
  for (const auto& entry : policy.revoked_certificates) {
    revoked.push_back({{"issuer_spki_sha256", entry.issuer_spki_sha256}, {"serial", entry.serial}});
  }
  return Json{{"format_version", 1},
              {"revoked_certificates", revoked},
              {"retired_root_spki_sha256", policy.retired_root_spki_sha256}}
             .dump(2) +
         '\n';
}

Expected<DenyPolicy> read_policy(int directory, const fs::path& path, PolicyOpen mode) {
  const File file(open_file(directory, path.filename().c_str(),
                            O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if (!file.valid()) {
    const int error = errno;
    if (error == ENOENT && mode == PolicyOpen::provision) {
      return DenyPolicy{};
    }
    return io_error(path, "open policy", error);
  }
  if (!protected_file(file.get())) {
    return policy_error(Errc::io_failed, path, "policy file is not protected");
  }
  std::string text;
  std::array<char, 4096> buffer{};
  for (;;) {
    const auto count = ::read(file.get(), buffer.data(), buffer.size());
    if (count > 0) {
      text.append(buffer.data(), static_cast<std::size_t>(count));
    } else if (count == 0) {
      return parse_policy(text, path);
    } else if (errno != EINTR) {
      return io_error(path, "read policy");
    }
  }
}

bool write_all(int fd, std::string_view text) {
  while (!text.empty()) {
    const auto count = ::write(fd, text.data(), text.size());
    if (count > 0) {
      text.remove_prefix(static_cast<std::size_t>(count));
    } else if (count == 0 || errno != EINTR) {
      return false;
    }
  }
  return true;
}

bool sync_file(int fd) {
  auto result = ::fsync(fd);
  while (result < 0 && errno == EINTR) {
    result = ::fsync(fd);
  }
  return result == 0;
}

Expected<Done> replace_policy(int directory, const fs::path& path, const DenyPolicy& policy) {
  const auto text = serialize_policy(policy);
  const auto name = path.filename().string();
  const auto temporary = name + ".tmp";
  if (::unlinkat(directory, temporary.c_str(), 0) != 0 && errno != ENOENT) {
    return io_error(path, "clear uncommitted policy");
  }
  const File file(open_file(directory, temporary.c_str(),
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, kPrivate));
  if (!file.valid()) {
    return io_error(path, "create temporary policy");
  }
  if (::fchmod(file.get(), kPrivate) != 0 || !write_all(file.get(), text) ||
      !sync_file(file.get()) ||
      ::renameat(directory, temporary.c_str(), directory, name.c_str()) != 0) {
    const auto error = io_error(path, "write, sync or rename policy");
    ::unlinkat(directory, temporary.c_str(), 0);
    return error;
  }
  if (!sync_file(directory)) {
    return io_error(path, "sync policy directory");
  }
  return Done{};
}

bool lock_exclusive(int fd) {
  auto result = ::flock(fd, LOCK_EX);
  while (result < 0 && errno == EINTR) {
    result = ::flock(fd, LOCK_EX);
  }
  return result == 0;
}

}  // namespace

bool valid_spki(std::string_view id) {
  constexpr std::size_t kSha256HexSize = 64;
  return id.size() == kSha256HexSize && lowercase_hex(id);
}

Expected<DenyPolicy> commit_policy(const fs::path& path, PolicyOpen mode,
                                   const std::function<Expected<Done>(DenyPolicy&)>& merge) {
  const auto parent = path.parent_path();
  const auto name = path.filename().string();
  if (!path.is_absolute() || name.empty() || name == "." || name == ".." ||
      name.ends_with(".lock") || name.ends_with(".tmp") ||
      path.native().find('\0') != std::string::npos) {
    return policy_error(Errc::invalid_argument, path, "invalid persistent policy path");
  }
  const File directory(
      open_file(AT_FDCWD, parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if (!directory.valid()) {
    return io_error(path, "open policy directory");
  }
  if (!protected_directory(directory.get())) {
    return policy_error(Errc::io_failed, path, "policy directory is not protected");
  }
  const auto lock_name = name + ".lock";
  const File lock(open_file(directory.get(), lock_name.c_str(),
                            O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, kPrivate));
  if (!lock.valid()) {
    return io_error(path, "open policy lock");
  }
  if (!protected_file(lock.get())) {
    return policy_error(Errc::io_failed, path, "policy lock is not protected");
  }
  if (!lock_exclusive(lock.get())) {
    return io_error(path, "lock policy");
  }
  if (::fchmod(lock.get(), kPrivate) != 0) {
    return io_error(path, "set lock permissions");
  }
  auto policy = read_policy(directory.get(), path, mode);
  if (!policy) {
    return policy;
  }
  const auto merged = merge(policy.value());
  if (!merged) {
    return Unexpected<Error>{merged.error()};
  }
  const auto committed = replace_policy(directory.get(), path, policy.value());
  if (!committed) {
    return Unexpected<Error>{committed.error()};
  }
  return policy;
}

}  // namespace phm::runtime::verify::detail
