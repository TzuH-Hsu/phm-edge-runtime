// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/download/staging.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <set>
#include <utility>
#include <vector>

#include "staging_fs.hpp"

namespace phm::runtime::download {
namespace {

using detail::inspect_entry;
using detail::inspect_fd;
using detail::inspect_regular_fd;
using detail::is_safe_component;
using detail::list_entries;
using detail::open_directory;
using detail::open_regular;
using detail::read_text;
using detail::remove_entry;
using detail::remove_tree;
using detail::retry_interrupted;
using detail::staging_error;
using detail::StagingFd;
using detail::sync_fd;
using detail::write_text;

constexpr auto kIdentity = ".identity";
constexpr auto kMetadata = ".download-state";
constexpr auto kPartSuffix = ".part";
constexpr mode_t kPartMode = 0644;

bool valid_identity(const StagedVersion& version) {
  return is_safe_component(version.channel) && !version.artifact_id.empty();
}

Unexpected<Error> invalid_identity() {
  return make_error(Errc::invalid_argument, "invalid staging identity");
}

bool valid_key(std::string_view key) { return is_safe_component(key) && key != ".tmp"; }

Unexpected<Error> invalid_key() {
  return make_error(Errc::invalid_argument, "invalid staging metadata key");
}

std::string identity_prefix(const StagedVersion& version) {
  return version.channel + '\0' + version.version.to_string() + '\0';
}

std::string identity(const StagedVersion& version) {
  return identity_prefix(version) + version.artifact_id;
}

Expected<std::optional<std::string>> read_identity(int dir) {
  const auto info = inspect_entry(dir, kIdentity);
  if (!info) {
    return Unexpected{info.error()};
  }
  if (!info.value() || !S_ISREG((info.value())->st_mode) || (info.value())->st_nlink != 1) {
    return std::optional<std::string>{};
  }
  return read_text(dir, kIdentity);
}

bool is_absent(const Error& error) { return error.code == Errc::not_found; }

Expected<StagingFd> open_staging_root(const std::filesystem::path& path) {
  if (path.empty() || path.native().find('\0') != std::string::npos) {
    return make_error(Errc::config_invalid, "invalid update.staging_dir");
  }
  auto dir = open_directory(AT_FDCWD, path.is_absolute() ? "/" : ".", false);
  for (const auto& component : path.relative_path()) {
    if (!dir) {
      break;
    }
    if (component.empty() || component == ".") {
      continue;
    }
    if (!is_safe_component(component.native())) {
      return make_error(Errc::config_invalid, "invalid update.staging_dir");
    }
    dir = open_directory(dir.value().get(), component.c_str(), false);
  }
  if (!dir) {
    return make_error(Errc::config_invalid, "invalid update.staging_dir: " + dir.error().message);
  }
  return dir;
}

Expected<StagingFd> open_child(int parent, const char* name, bool create) {
  auto child = open_directory(parent, name, create);
  if (!child) {
    return child;
  }
  const auto here = inspect_fd(child.value().get());
  const auto above = inspect_fd(parent);
  if (!here || !above) {
    return !here ? Unexpected{here.error()} : Unexpected{above.error()};
  }
  if (here.value().st_dev != above.value().st_dev) {
    return staging_error("open mounted staging directory", EXDEV);
  }
  return child;
}

Expected<StagingFd> bound_directory(int root, const StagedVersion& version) {
  if (!valid_identity(version)) {
    return invalid_identity();
  }
  const auto channel = open_child(root, version.channel.c_str(), false);
  if (!channel) {
    return Unexpected{channel.error()};
  }
  auto dir = open_child(channel.value().get(), version.version.to_string().c_str(), false);
  if (!dir) {
    return dir;
  }
  const auto existing = read_identity(dir.value().get());
  if (!existing) {
    return Unexpected{existing.error()};
  }
  if (existing.value() != identity(version)) {
    return make_error(Errc::invalid_argument, "staging directory does not own this identity");
  }
  return dir;
}

Expected<std::vector<std::string>> name_components(std::string_view name) {
  const auto first = name.substr(0, name.find('/'));
  if (name != "manifest.json" && name != "manifest.json.sig" && name != "bundle.raucb" &&
      (first != "files" || name.size() == first.size())) {
    return make_error(Errc::invalid_argument, "invalid staging file name");
  }
  std::vector<std::string> components;
  for (;;) {
    const auto separator = name.find('/');
    const auto component = name.substr(0, separator);
    if (!is_safe_component(component)) {
      return make_error(Errc::invalid_argument, "invalid staging path component");
    }
    components.emplace_back(component);
    if (separator == std::string_view::npos) {
      return components;
    }
    name.remove_prefix(separator + 1);
  }
}

struct EntryPath {
  StagingFd parent;
  std::string name;
};

Expected<EntryPath> payload_entry(int root, const StagedVersion& version, std::string_view name,
                                  bool create) {
  auto components = name_components(name);
  if (!components) {
    return Unexpected{components.error()};
  }
  auto dir = bound_directory(root, version);
  auto final = std::move(components.value().back());
  components.value().pop_back();
  for (const auto& component : components.value()) {
    if (!dir) {
      break;
    }
    dir = open_child(dir.value().get(), component.c_str(), create);
  }
  if (!dir) {
    return Unexpected{dir.error()};
  }
  return EntryPath{.parent = std::move(dir.value()), .name = std::move(final)};
}

bool same_file(const struct stat& lhs, const struct stat& rhs) {
  return lhs.st_dev == rhs.st_dev && lhs.st_ino == rhs.st_ino;
}

bool safe_channel_root(const std::filesystem::path& channel, const struct stat& staging) {
  if (channel.native().find('\0') != std::string::npos) {
    return false;
  }
  // A configured channel may be named through an alias. Inspect its actual ancestors.
  StagingFd current{retry_interrupted([&] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open without creation.
    return ::open(channel.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  })};
  auto status = inspect_fd(current.get());
  if (!status || status.value().st_dev != staging.st_dev) {
    return false;
  }
  while (!same_file(status.value(), staging)) {
    auto above = open_directory(current.get(), "..", false);
    if (!above) {
      return false;
    }
    auto parent = inspect_fd(above.value().get());
    if (!parent) {
      return false;
    }
    if (same_file(status.value(), parent.value())) {
      return true;
    }
    current = std::move(above).value();
    status = parent;
  }
  return false;
}

Expected<Done> check_published_source(int dir, const char* name, int writer) {
  const auto expected = inspect_regular_fd(writer);
  const auto actual = inspect_entry(dir, name);
  if (!expected || !actual) {
    return !expected ? Unexpected{expected.error()} : Unexpected{actual.error()};
  }
  if (actual.value() && S_ISLNK((actual.value())->st_mode)) {
    return staging_error("inspect staged candidate", ELOOP);
  }
  if (!actual.value() || !same_file(expected.value(), *actual.value())) {
    return make_error(Errc::io_failed, "staged candidate changed before publication");
  }
  return Done{};
}

Expected<Done> check_destination(int dir, const char* name) {
  const auto info = inspect_entry(dir, name);
  if (!info) {
    return Unexpected{info.error()};
  }
  if (info.value() && S_ISLNK((info.value())->st_mode)) {
    return staging_error("inspect staging destination", ELOOP);
  }
  if (info.value() && (!S_ISREG((info.value())->st_mode) || (info.value())->st_nlink != 1)) {
    return make_error(Errc::io_failed, "staging destination must be a singly linked regular file");
  }
  return Done{};
}

Expected<bool> kept_directory(int channel, const std::string& name, const std::string& version,
                              std::span<const StagedVersion> keep) {
  const auto info = inspect_entry(channel, version.c_str());
  if (!info) {
    return Unexpected{info.error()};
  }
  if (!info.value() || !S_ISDIR((info.value())->st_mode)) {
    return false;
  }
  const auto dir = open_child(channel, version.c_str(), false);
  if (!dir) {
    return Unexpected{dir.error()};
  }
  const auto stored = read_identity(dir.value().get());
  if (!stored) {
    return Unexpected{stored.error()};
  }
  return std::ranges::any_of(keep, [&](const auto& desired) {
    return desired.channel == name && desired.version.to_string() == version &&
           stored.value() == identity(desired);
  });
}

Expected<Done> clean_channel(int root, const std::string& name,
                             std::span<const StagedVersion> keep) {
  const auto entry = inspect_entry(root, name.c_str());
  if (!entry) {
    return Unexpected{entry.error()};
  }
  if (!entry.value() || !S_ISDIR((entry.value())->st_mode)) {
    return remove_entry(root, name.c_str());
  }
  const auto channel = open_child(root, name.c_str(), false);
  if (!channel) {
    return Unexpected{channel.error()};
  }
  const auto versions = list_entries(channel.value().get());
  if (!versions) {
    return Unexpected{versions.error()};
  }
  bool retained = false;
  for (const auto& version : versions.value()) {
    const auto keep_this = kept_directory(channel.value().get(), name, version, keep);
    if (!keep_this) {
      return Unexpected{keep_this.error()};
    }
    if (keep_this.value()) {
      retained = true;
    } else if (auto removed = remove_tree(channel.value().get(), version.c_str()); !removed) {
      return removed;
    }
  }
  return retained ? Expected<Done>{Done{}} : remove_tree(root, name.c_str());
}

struct PayloadPaths {
  std::set<std::string, std::less<>> files;
  std::set<std::string, std::less<>> directories;
};

Expected<PayloadPaths> payload_paths(std::span<const std::string> signed_paths) {
  PayloadPaths paths;
  paths.directories.emplace("");
  for (const auto& file : signed_paths) {
    if (const auto validated = name_components("files/" + file); !validated) {
      return Unexpected{validated.error()};
    }
    if (!paths.files.insert(file).second) {
      return make_error(Errc::invalid_argument, "duplicate staged payload path");
    }
    for (auto slash = file.rfind('/'); slash != std::string::npos;
         slash = file.rfind('/', slash - 1)) {
      paths.directories.insert(file.substr(0, slash));
    }
  }
  if (std::ranges::any_of(paths.directories,
                          [&paths](const auto& name) { return paths.files.contains(name); })) {
    return make_error(Errc::invalid_argument, "staged payload path is also a directory");
  }
  return paths;
}

Expected<StagingFd> payload_directory(int files, const std::string& relative) {
  auto dir = open_directory(files, ".", false);
  for (const auto& component : std::filesystem::path{relative}) {
    if (!dir) {
      break;
    }
    dir = open_child(dir.value().get(), component.c_str(), false);
  }
  return dir;
}

Expected<std::size_t> prune_payload_directory(int dir, const std::string& parent,
                                              const PayloadPaths& paths) {
  const auto entries = list_entries(dir);
  if (!entries) {
    return Unexpected{entries.error()};
  }
  std::size_t listed = 0;
  for (const auto& name : entries.value()) {
    auto path = parent;
    if (!path.empty()) {
      path.push_back('/');
    }
    path += name;
    if (paths.directories.contains(path)) {
      continue;
    }
    if (paths.files.contains(path)) {
      if (const auto file = open_regular(dir, name.c_str(), O_RDONLY); !file) {
        return Unexpected{file.error()};
      }
      ++listed;
    } else if (const auto removed = remove_tree(dir, name.c_str()); !removed) {
      return Unexpected{removed.error()};
    }
  }
  if (const auto synced = sync_fd(dir); !synced) {
    return Unexpected{synced.error()};
  }
  return listed;
}

Expected<StagingFd> metadata_dir(int root, const StagedVersion& version, bool create) {
  const auto dir = bound_directory(root, version);
  if (!dir) {
    return Unexpected{dir.error()};
  }
  return open_child(dir.value().get(), kMetadata, create);
}

Expected<std::optional<std::string>> read_metadata_at(const Expected<StagingFd>& dir,
                                                      std::string_view key) {
  if (!dir) {
    if (is_absent(dir.error())) {
      return std::optional<std::string>{};
    }
    return Unexpected{dir.error()};
  }
  return read_text(dir.value().get(), std::string{key}.c_str());
}

Expected<Done> write_metadata_at(const Expected<StagingFd>& dir, std::string_view key,
                                 std::string_view contents) {
  if (!dir) {
    return Unexpected{dir.error()};
  }
  return write_text(dir.value().get(), std::string{key}.c_str(), contents);
}

Expected<Done> remove_metadata_at(const Expected<StagingFd>& dir, std::string_view key) {
  if (!dir) {
    return is_absent(dir.error()) ? Expected<Done>{Done{}} : Unexpected{dir.error()};
  }
  return remove_entry(dir.value().get(), std::string{key}.c_str());
}

}  // namespace

ReadFile::ReadFile(StagingFd file, std::uint64_t size) : file_{std::move(file)}, size_{size} {}
int ReadFile::fd() const noexcept { return file_.get(); }
std::uint64_t ReadFile::size() const noexcept { return size_; }

StagingLock::StagingLock(StagingFd directory) : directory_{std::move(directory)} {}

PartFile::PartFile(StagingFd directory, StagingFd writer, StagingFd reader, std::string name,
                   std::uint64_t size)
    : directory_{std::move(directory)},
      writer_{std::move(writer)},
      reader_{std::move(reader)},
      name_{std::move(name)},
      size_{size} {}

int PartFile::fd() const noexcept { return reader_.get(); }
std::uint64_t PartFile::size() const noexcept { return size_; }

Expected<Done> PartFile::truncate_to_zero() { return truncate_to(0); }

Expected<Done> PartFile::truncate_to(std::uint64_t length) {
  if (length > size_) {
    return make_error(Errc::invalid_argument, "cannot extend a staged prefix by truncating");
  }
  if (retry_interrupted([&] { return ::ftruncate(writer_.get(), static_cast<off_t>(length)); }) ==
      -1) {
    return staging_error("truncate staged prefix", errno);
  }
  size_ = length;
  return Done{};
}

Expected<Done> PartFile::append(std::span<const std::byte> bytes) {
  constexpr auto kMaxSize = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
  if (bytes.size() > kMaxSize - size_) {
    return make_error(Errc::io_failed, "staged file size overflow");
  }
  while (!bytes.empty()) {
    const auto written = detail::write_bytes(writer_.get(), bytes);
    if (!written) {
      return Unexpected{written.error()};
    }
    bytes = bytes.subspan(written.value());
    size_ += written.value();
  }
  return Done{};
}

Expected<Done> PartFile::sync() const {
  if (auto synced = sync_fd(writer_.get()); !synced) {
    return synced;
  }
  return sync_fd(directory_.get());
}

Expected<Done> PartFile::complete() && {
  const PartFile candidate{std::move(*this)};
  if (auto synced = sync_fd(candidate.writer_.get()); !synced) {
    return synced;
  }
  const auto part = candidate.name_ + kPartSuffix;
  const auto dir = candidate.directory_.get();
  const auto* final_name = candidate.name_.c_str();
  if (auto destination = check_destination(dir, final_name); !destination) {
    return destination;
  }
  if (auto source = check_published_source(dir, part.c_str(), candidate.writer_.get()); !source) {
    return source;
  }
  if (retry_interrupted([&] { return ::renameat(dir, part.c_str(), dir, final_name); }) == -1) {
    return staging_error("publish staged file", errno);
  }
  return sync_fd(dir);
}

StagingArea::StagingArea(std::filesystem::path directory, StagingFd fd)
    : directory_{std::move(directory)}, fd_{std::move(fd)} {}

Expected<StagingArea> StagingArea::open(
    const std::filesystem::path& staging_dir,
    std::span<const std::filesystem::path> directory_channel_roots) {
  auto root = open_staging_root(staging_dir);
  if (!root) {
    return Unexpected{root.error()};
  }
  const auto root_info = inspect_fd(root.value().get());
  const auto above = open_directory(root.value().get(), "..", false);
  if (!root_info || !above) {
    return make_error(Errc::config_invalid, "cannot inspect update.staging_dir");
  }
  const auto above_info = inspect_fd(above.value().get());
  if (!above_info || same_file(root_info.value(), above_info.value())) {
    return make_error(Errc::config_invalid, "update.staging_dir must be a dedicated directory");
  }
  for (const auto& channel : directory_channel_roots) {
    if (!safe_channel_root(channel, root_info.value())) {
      return make_error(Errc::config_invalid,
                        "invalid directory channel root for staging: " + channel.string());
    }
  }
  return StagingArea{staging_dir, std::move(root.value())};
}

Expected<StagingLock> StagingArea::lock() const {
  auto dir = open_directory(fd_.get(), ".", false);
  if (!dir) {
    return Unexpected{dir.error()};
  }
  if (retry_interrupted([&] { return ::flock(dir.value().get(), LOCK_EX | LOCK_NB); }) == -1) {
    if (errno == EWOULDBLOCK) {
      return make_error(Errc::busy, "staging is locked");
    }
    return staging_error("lock staging directory", errno);
  }
  return StagingLock{std::move(dir.value())};
}

Expected<Done> StagingArea::bind(const StagedVersion& version) {
  if (!valid_identity(version)) {
    return invalid_identity();
  }
  const auto channel = open_child(fd_.get(), version.channel.c_str(), true);
  if (!channel) {
    return Unexpected{channel.error()};
  }
  const auto name = version.version.to_string();
  const auto parent = channel.value().get();
  const auto entry = inspect_entry(parent, name.c_str());
  if (!entry) {
    return Unexpected{entry.error()};
  }
  const auto expected = identity(version);
  if (entry.value() && S_ISLNK(entry.value()->st_mode)) {
    return staging_error("bind staging directory", ELOOP);
  }
  if (entry.value() && S_ISDIR(entry.value()->st_mode)) {
    const auto dir = open_child(parent, name.c_str(), true);
    if (!dir) {
      return Unexpected{dir.error()};
    }
    const auto existing = read_identity(dir.value().get());
    if (!existing) {
      return Unexpected{existing.error()};
    }
    if (existing.value() == expected) {
      return sync_fd(dir.value().get());
    }
  }
  if (entry.value()) {
    if (auto removed = remove_tree(parent, name.c_str()); !removed) {
      return removed;
    }
  }
  const auto dir = open_child(parent, name.c_str(), true);
  if (!dir) {
    return Unexpected{dir.error()};
  }
  return write_text(dir.value().get(), kIdentity, expected);
}

Expected<PartFile> StagingArea::open_part(const StagedVersion& version,
                                          std::string_view relative_name) {
  auto destination = payload_entry(fd_.get(), version, relative_name, true);
  if (!destination) {
    return Unexpected{destination.error()};
  }
  if (const auto valid =
          check_destination(destination.value().parent.get(), destination.value().name.c_str());
      !valid) {
    return Unexpected{valid.error()};
  }
  const auto dir = destination.value().parent.get();
  const auto part = destination.value().name + kPartSuffix;
  auto writer = open_regular(dir, part.c_str(), O_WRONLY | O_CREAT | O_APPEND, kPartMode);
  if (!writer) {
    return Unexpected{writer.error()};
  }
  auto reader = open_regular(dir, part.c_str(), O_RDONLY);
  if (!reader) {
    return Unexpected{reader.error()};
  }
  const auto writer_info = inspect_regular_fd(writer.value().get());
  const auto reader_info = inspect_regular_fd(reader.value().get());
  if (!writer_info || !reader_info) {
    return !writer_info ? Unexpected{writer_info.error()} : Unexpected{reader_info.error()};
  }
  if (!same_file(writer_info.value(), reader_info.value())) {
    return make_error(Errc::io_failed, "staged writer and reader refer to different files");
  }
  return PartFile{std::move(destination.value().parent), std::move(writer.value()),
                  std::move(reader.value()), std::move(destination.value().name),
                  static_cast<std::uint64_t>(writer_info.value().st_size)};
}

Expected<std::optional<ReadFile>> StagingArea::open_complete(const StagedVersion& version,
                                                             std::string_view relative_name) const {
  const auto entry = payload_entry(fd_.get(), version, relative_name, false);
  if (!entry) {
    if (is_absent(entry.error())) {
      return std::optional<ReadFile>{};
    }
    return Unexpected{entry.error()};
  }
  auto file = open_regular(entry.value().parent.get(), entry.value().name.c_str(), O_RDONLY);
  if (!file) {
    if (is_absent(file.error())) {
      return std::optional<ReadFile>{};
    }
    return Unexpected{file.error()};
  }
  const auto info = inspect_regular_fd(file.value().get());
  if (!info) {
    return Unexpected{info.error()};
  }
  // A previous publication can be visible after a failed parent-directory sync.
  if (const auto synced = sync_fd(entry.value().parent.get()); !synced) {
    return Unexpected{synced.error()};
  }
  return std::optional{
      ReadFile{std::move(file.value()), static_cast<std::uint64_t>(info.value().st_size)}};
}

Expected<bool> StagingArea::is_complete(const StagedVersion& version,
                                        std::string_view relative_name) const {
  const auto file = open_complete(version, relative_name);
  if (!file) {
    return Unexpected{file.error()};
  }
  return file.value().has_value();
}

Expected<Done> StagingArea::remove_file(const StagedVersion& version,
                                        std::string_view relative_name) {
  const auto entry = payload_entry(fd_.get(), version, relative_name, false);
  if (!entry) {
    return is_absent(entry.error()) ? Expected<Done>{Done{}} : Unexpected{entry.error()};
  }
  return remove_entry(entry.value().parent.get(), entry.value().name.c_str());
}

Expected<Done> StagingArea::remove_part(const StagedVersion& version,
                                        std::string_view relative_name) {
  const auto entry = payload_entry(fd_.get(), version, relative_name, false);
  if (!entry) {
    return is_absent(entry.error()) ? Expected<Done>{Done{}} : Unexpected{entry.error()};
  }
  return remove_entry(entry.value().parent.get(), (entry.value().name + kPartSuffix).c_str());
}

Expected<Done> StagingArea::retain_payloads(const StagedVersion& version,
                                            std::span<const std::string> signed_paths) {
  const auto paths = payload_paths(signed_paths);
  if (!paths) {
    return Unexpected{paths.error()};
  }
  const auto directory = bound_directory(fd_.get(), version);
  if (!directory) {
    return Unexpected{directory.error()};
  }
  const auto files = open_child(directory.value().get(), "files", true);
  if (!files) {
    return Unexpected{files.error()};
  }
  std::size_t retained = 0;
  for (const auto& relative : paths.value().directories) {
    const auto dir = payload_directory(files.value().get(), relative);
    if (!dir) {
      return Unexpected{dir.error()};
    }
    const auto count = prune_payload_directory(dir.value().get(), relative, paths.value());
    if (!count) {
      return Unexpected{count.error()};
    }
    retained += count.value();
  }
  if (retained != paths.value().files.size()) {
    return make_error(Errc::io_failed, "signed staged payload is missing");
  }
  return Done{};
}

Expected<Done> StagingArea::remove_version(const StagedVersion& version) {
  if (!valid_identity(version)) {
    return invalid_identity();
  }
  const auto channel = open_child(fd_.get(), version.channel.c_str(), false);
  if (!channel) {
    return is_absent(channel.error()) ? sync_fd(fd_.get()) : Unexpected{channel.error()};
  }
  const auto name = version.version.to_string();
  const auto dir = open_child(channel.value().get(), name.c_str(), false);
  if (!dir) {
    // A non-directory entry occupies the version basename. Remove it without following it.
    const auto info = inspect_entry(channel.value().get(), name.c_str());
    if (info && (!info.value() || !S_ISDIR((info.value())->st_mode))) {
      return remove_entry(channel.value().get(), name.c_str());
    }
    return Unexpected{dir.error()};
  }
  const auto existing = read_identity(dir.value().get());
  if (!existing) {
    return Unexpected{existing.error()};
  }
  const auto prefix = identity_prefix(version);
  if (existing.value() && (existing.value())->starts_with(prefix) &&
      (existing.value())->size() > prefix.size() && existing.value() != identity(version)) {
    return Done{};
  }
  return remove_tree(channel.value().get(), name.c_str());
}

Expected<Done> StagingArea::remove_all_except(std::span<const StagedVersion> keep) {
  if (!std::ranges::all_of(keep, valid_identity)) {
    return invalid_identity();
  }
  const auto entries = list_entries(fd_.get());
  if (!entries) {
    return Unexpected{entries.error()};
  }
  for (const auto& name : entries.value()) {
    if (auto cleaned = clean_channel(fd_.get(), name, keep); !cleaned) {
      return cleaned;
    }
  }
  return sync_fd(fd_.get());
}

Expected<std::optional<std::string>> StagingArea::read_metadata(const StagedVersion& version,
                                                                std::string_view key) const {
  if (!valid_key(key)) {
    return invalid_key();
  }
  return read_metadata_at(metadata_dir(fd_.get(), version, false), key);
}

Expected<Done> StagingArea::write_metadata(const StagedVersion& version, std::string_view key,
                                           std::string_view contents) {
  if (!valid_key(key)) {
    return invalid_key();
  }
  return write_metadata_at(metadata_dir(fd_.get(), version, true), key, contents);
}

Expected<Done> StagingArea::remove_metadata(const StagedVersion& version, std::string_view key) {
  if (!valid_key(key)) {
    return invalid_key();
  }
  return remove_metadata_at(metadata_dir(fd_.get(), version, false), key);
}

std::filesystem::path StagingArea::version_dir(const StagedVersion& version) const {
  return directory_ / version.channel / version.version.to_string();
}

std::filesystem::path StagingArea::files_dir(const StagedVersion& version) const {
  return version_dir(version) / "files";
}

std::filesystem::path StagingArea::bundle_path(const StagedVersion& version) const {
  return version_dir(version) / "bundle.raucb";
}

}  // namespace phm::runtime::download
