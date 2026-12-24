// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/directory_channel.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <ranges>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "phm/runtime/state/state_store.hpp"
#include "phm/runtime/verify/manifest.hpp"
#include "phm/runtime/verify/manifest_checks.hpp"
#include "verify/staged_files.hpp"

namespace phm::runtime::channel {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kVersions = "versions";
constexpr std::string_view kCurrent = "current";
// Outside versions/, where every valid release name, also ".example", is a package.
constexpr std::string_view kPartial = ".partial";
constexpr std::string_view kNewLink = ".current.new";
constexpr std::string_view kManifest = "manifest.json";
constexpr std::string_view kSignature = "manifest.json.sig";
constexpr std::string_view kPayloads = "files";
constexpr auto kDirectoryMode = fs::perms::owner_all | fs::perms::group_read |
                                fs::perms::group_exec | fs::perms::others_read |
                                fs::perms::others_exec;
// Applications read packages under other accounts.
constexpr auto kFileMode =
    fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read;

Unexpected<Error> io_error(std::string_view operation, const fs::path& path,
                           const std::error_code& error) {
  return make_error(Errc::io_failed,
                    std::string{operation} + " " + path.string() + ": " + error.message());
}

Unexpected<Error> mismatch(const fs::path& path, std::string_view reason) {
  return make_error(Errc::parse_failed, path.string() + " " + std::string{reason});
}

Unexpected<Error> invalid_name() {
  return make_error(Errc::invalid_argument, "invalid package name");
}

// The type of the entry itself, without following a link.
Expected<fs::file_type> entry_type(const fs::path& path) {
  std::error_code error;
  const auto type = fs::symlink_status(path, error).type();
  if (type == fs::file_type::none) {
    return io_error("inspect", path, error);
  }
  return type;
}

Expected<bool> is_present(const fs::path& path) {
  const auto type = entry_type(path);
  if (!type) {
    return Unexpected{type.error()};
  }
  return type.value() != fs::file_type::not_found;
}

Expected<Done> make_directory(const fs::path& path) {
  std::error_code error;
  if (fs::create_directory(path, error); error) {
    return io_error("create directory", path, error);
  }
  // Applications read packages under other accounts, also with a restrictive umask here.
  if (fs::permissions(path, kDirectoryMode, error); error) {
    return io_error("set mode of", path, error);
  }
  return Done{};
}

Expected<Done> delete_tree(const fs::path& path) {
  std::error_code error;
  if (fs::remove_all(path, error); error) {
    return io_error("remove", path, error);
  }
  return Done{};
}

Expected<Done> require_type(const fs::path& path, fs::file_type expected) {
  const auto type = entry_type(path);
  if (!type) {
    return Unexpected{type.error()};
  }
  if (type.value() != expected) {
    return mismatch(path, "is missing or has the wrong file type");
  }
  return Done{};
}

struct PackageFile {
  std::string path;  // the listed path, normalised
  fs::perms mode;
};

struct PackageFiles {
  std::string manifest;  // the bytes of manifest.json
  std::vector<PackageFile> files;
};

Expected<Done> check_payload(const fs::path& directory, const std::string& path,
                             const std::optional<std::uint64_t>& size) {
  const auto file = directory / path;
  const auto linked = verify::listed_path_has_symlink(directory, path);
  if (!linked) {
    return Unexpected{linked.error()};
  }
  if (linked.value()) {
    return mismatch(file, "is reached through a symbolic link");
  }
  if (auto regular = require_type(file, fs::file_type::regular); !regular) {
    return regular;
  }
  std::error_code error;
  const auto actual = fs::file_size(file, error);
  if (error) {
    return io_error("inspect", file, error);
  }
  if (size && actual != *size) {
    return mismatch(file, "has another size than its manifest lists");
  }
  return Done{};
}

// Checks that the manifest names the package and that every file it lists is
// present. Signatures and file contents are the verifier's concern.
Expected<PackageFiles> read_package(const fs::path& directory, const fs::path& payloads,
                                    const PackageRef& package, ChannelKind kind) {
  if (const auto present = require_type(directory, fs::file_type::directory); !present) {
    return Unexpected{present.error()};
  }
  const auto manifest_file = directory / kManifest;
  for (const auto& file : {manifest_file, directory / kSignature}) {
    if (const auto regular = require_type(file, fs::file_type::regular); !regular) {
      return Unexpected{regular.error()};
    }
  }
  auto bytes = state::make_posix_file_ops()->read_file(manifest_file);
  if (!bytes) {
    return Unexpected{bytes.error()};
  }
  PackageFiles package_files{.manifest = std::move(bytes).value().value_or(""), .files = {}};
  const auto manifest = verify::parse_manifest(package_files.manifest, kind);
  if (!manifest) {
    return make_error(manifest.error().code,
                      manifest_file.string() + ": " + manifest.error().message);
  }
  if (PackageRef{.name = manifest.value().name, .version = manifest.value().version} != package) {
    return mismatch(manifest_file, "does not declare " + package.directory_name());
  }
  for (const auto& file : manifest.value().files) {
    auto path = verify::normalise_listed_path(file.path);
    const auto first = path ? path->substr(0, path->find('/')) : std::string{};
    if (!path || first == kManifest || first == kSignature) {
      return mismatch(manifest_file, "lists a path that is not allowed");
    }
    if (const auto present = check_payload(payloads, *path, file.size); !present) {
      return Unexpected{present.error()};
    }
    const auto mode = kind == ChannelKind::application ? verify::parse_file_mode(file.mode)
                                                       : std::optional{kFileMode};
    if (!mode) {
      return mismatch(manifest_file, "lists a file mode that is not allowed");
    }
    package_files.files.push_back({.path = std::move(*path), .mode = *mode});
  }
  return package_files;
}

// An application file without its mode bits would not run after the switch.
Expected<Done> check_modes(const fs::path& directory, const std::vector<PackageFile>& files) {
  for (const auto& file : files) {
    std::error_code error;
    const auto actual = fs::symlink_status(directory / file.path, error).permissions();
    if (error) {
      return io_error("inspect", directory / file.path, error);
    }
    if (actual != file.mode) {
      return mismatch(directory / file.path, "has another mode than its manifest lists");
    }
  }
  return Done{};
}

// root and every directory below it that a listed path needs, parents first.
std::set<fs::path> package_directories(const fs::path& root,
                                       const std::vector<PackageFile>& files) {
  std::set<fs::path> directories{root};
  for (const auto& file : files) {
    for (auto parent = fs::path{file.path}.parent_path(); !parent.empty();
         parent = parent.parent_path()) {
      directories.insert(root / parent);
    }
  }
  return directories;
}

// Writes the package's files, without the staging-only files/ level, and syncs them.
Expected<Done> copy_package(LinkOps& link_ops, const fs::path& staged,
                            const std::vector<PackageFile>& files, const fs::path& target) {
  const auto directories = package_directories(target, files);
  for (const auto& directory : directories) {
    if (auto created = make_directory(directory); !created) {
      return created;
    }
  }
  for (const auto name : {kManifest, kSignature}) {
    if (auto copied = link_ops.copy_file(staged / name, target / name, kFileMode); !copied) {
      return copied;
    }
  }
  for (const auto& [path, mode] : files) {
    if (auto copied = link_ops.copy_file(staged / kPayloads / path, target / path, mode); !copied) {
      return copied;
    }
  }
  for (const auto& directory : directories) {
    if (auto synced = link_ops.sync_directory(directory); !synced) {
      return synced;
    }
  }
  return Done{};
}

// Makes <root>/.partial ready for a new entry with this name.
Expected<fs::path> clear_partial(const fs::path& root, const PackageRef& package) {
  const auto parent = root / kPartial;
  if (const auto created = make_directory(parent); !created) {
    return Unexpected{created.error()};
  }
  auto partial = parent / package.directory_name();
  if (const auto removed = delete_tree(partial); !removed) {
    return Unexpected{removed.error()};
  }
  return partial;
}

Expected<Done> check_file_systems(const DirectoryChannelOptions& options) {
  struct stat root{};
  struct stat staging{};
  if (::stat(options.root_dir.c_str(), &root) == -1 || !S_ISDIR(root.st_mode)) {
    return make_error(Errc::config_invalid,
                      "root_dir is not a directory: " + options.root_dir.string());
  }
  if (::stat(options.staging_dir.c_str(), &staging) == -1 || !S_ISDIR(staging.st_mode)) {
    return make_error(Errc::config_invalid,
                      "staging_dir is not a directory: " + options.staging_dir.string());
  }
  if (root.st_dev != staging.st_dev) {
    return make_error(Errc::config_invalid, "root_dir and staging_dir are on different file " +
                                                ("systems: " + options.root_dir.string()));
  }
  return Done{};
}

}  // namespace

DirectoryChannel::DirectoryChannel(DirectoryChannelOptions options,
                                   std::unique_ptr<LinkOps> link_ops)
    : options_{std::move(options)},
      link_ops_{std::move(link_ops)},
      versions_{options_.root_dir / kVersions} {}

Expected<std::unique_ptr<DirectoryChannel>> DirectoryChannel::open(
    DirectoryChannelOptions options, std::unique_ptr<LinkOps> link_ops) {
  if (options.kind == ChannelKind::image || !is_valid_release_name(options.name) || !link_ops) {
    return make_error(Errc::invalid_argument, "invalid directory channel options");
  }
  if (const auto usable = check_file_systems(options); !usable) {
    return Unexpected{usable.error()};
  }
  // std::make_unique cannot reach the private constructor.
  std::unique_ptr<DirectoryChannel> channel{
      new DirectoryChannel{std::move(options), std::move(link_ops)}};
  const auto type = entry_type(channel->versions_);
  if (!type) {
    return Unexpected{type.error()};
  }
  if (type.value() != fs::file_type::not_found && type.value() != fs::file_type::directory) {
    return make_error(Errc::config_invalid, channel->versions_.string() + " is not a directory");
  }
  // Also when it exists: an earlier call may have stopped before it set the mode.
  if (const auto created = make_directory(channel->versions_); !created) {
    return Unexpected{created.error()};
  }
  for (const auto name : {kNewLink, kPartial}) {
    if (const auto removed = delete_tree(channel->options_.root_dir / name); !removed) {
      return Unexpected{removed.error()};
    }
  }
  return channel;
}

const std::string& DirectoryChannel::name() const { return options_.name; }

ChannelKind DirectoryChannel::kind() const { return options_.kind; }

fs::path DirectoryChannel::package_dir(const PackageRef& package) const {
  return versions_ / package.directory_name();
}

Expected<std::optional<PackageRef>> DirectoryChannel::running_package() const {
  const auto link = options_.root_dir / kCurrent;
  const auto type = entry_type(link);
  if (!type) {
    return Unexpected{type.error()};
  }
  if (type.value() == fs::file_type::not_found) {
    return std::optional<PackageRef>{};
  }
  if (type.value() != fs::file_type::symlink) {
    return mismatch(link, "is not a symbolic link");
  }
  std::error_code error;
  const auto target = fs::read_symlink(link, error);
  if (error) {
    return io_error("read link", link, error);
  }
  const auto prefix = std::string{kVersions} + '/';
  if (target.native().starts_with(prefix)) {
    auto package =
        PackageRef::parse_directory_name(std::string_view{target.native()}.substr(prefix.size()));
    if (package) {
      return package;
    }
  }
  return mismatch(link, "does not point at versions/NAME-MAJOR.MINOR.PATCH");
}

Expected<std::vector<PackageRef>> DirectoryChannel::retained_packages() const {
  std::vector<PackageRef> packages;
  std::error_code error;
  for (auto entry = fs::directory_iterator{versions_, error};
       !error && entry != fs::directory_iterator{}; entry.increment(error)) {
    if (auto package = PackageRef::parse_directory_name(entry->path().filename().native())) {
      packages.push_back(*std::move(package));
    }
  }
  if (error) {
    return io_error("list", versions_, error);
  }
  std::ranges::sort(packages, [](const PackageRef& left, const PackageRef& right) {
    return left.version != right.version ? left.version > right.version : left.name < right.name;
  });
  return packages;
}

Expected<Done> DirectoryChannel::switch_to(const PackageRef& staged) {
  if (!is_valid_release_name(staged.name)) {
    return invalid_name();
  }
  const auto source = options_.staging_dir / options_.name / staged.version.to_string();
  if (auto installed = install(staged, source); !installed) {
    return installed;
  }
  return point_current_at(staged);
}

Expected<Done> DirectoryChannel::roll_back_to(const PackageRef& safe) {
  return is_valid_release_name(safe.name) ? point_current_at(safe) : invalid_name();
}

Expected<Done> DirectoryChannel::install(const PackageRef& package, const fs::path& staged) {
  const auto target = package_dir(package);
  const auto installed = is_present(target);
  const auto available = is_present(staged);
  if (!installed || !available) {
    return !installed ? Unexpected{installed.error()} : Unexpected{available.error()};
  }
  if (!available.value()) {
    if (installed.value()) {
      return Done{};
    }
    return make_error(Errc::not_found, package.directory_name() + " is not staged or installed");
  }
  const auto files = read_package(staged, staged / kPayloads, package, options_.kind);
  if (!files) {
    return Unexpected{files.error()};
  }
  if (installed.value()) {
    const auto existing = read_package(target, target, package, options_.kind);
    if (existing && existing.value().manifest != files.value().manifest) {
      return make_error(Errc::invalid_argument,
                        "another package is installed as " + package.directory_name());
    }
    const auto running = running_package();
    if (!running) {
      return Unexpected{running.error()};
    }
    if (running.value() == package) {
      return Done{};
    }
    // Only the staged copy was just verified. It stays until the switch is complete.
    if (auto discarded = discard(package); !discarded) {
      return discarded;
    }
  }

  const auto cleared = clear_partial(options_.root_dir, package);
  if (!cleared) {
    return Unexpected{cleared.error()};
  }
  const auto& partial = cleared.value();
  if (auto copied = copy_package(*link_ops_, staged, files.value().files, partial); !copied) {
    return copied;
  }
  return link_ops_->rename(partial, target);
}

Expected<Done> DirectoryChannel::point_current_at(const PackageRef& package) {
  const auto directory = package_dir(package);
  const auto installed = is_present(directory);
  if (!installed) {
    return Unexpected{installed.error()};
  }
  if (!installed.value()) {
    return make_error(Errc::not_found, package.directory_name() + " is not installed");
  }
  const auto complete = read_package(directory, directory, package, options_.kind);
  if (!complete) {
    return Unexpected{complete.error()};
  }
  if (options_.kind == ChannelKind::application) {
    if (auto modes = check_modes(directory, complete.value().files); !modes) {
      return modes;
    }
  }
  const auto running = running_package();
  if (!running) {
    return Unexpected{running.error()};
  }
  // An earlier call may have stopped before it synced either directory.
  if (auto synced = link_ops_->sync_directory(versions_); !synced) {
    return synced;
  }
  if (running.value() == package) {
    return link_ops_->sync_directory(options_.root_dir);
  }

  const auto new_link = options_.root_dir / kNewLink;
  if (auto removed = delete_tree(new_link); !removed) {
    return removed;
  }
  const auto target = fs::path{kVersions} / package.directory_name();
  if (auto created = link_ops_->create_symlink(target, new_link); !created) {
    return created;
  }
  if (auto synced = link_ops_->sync_directory(options_.root_dir); !synced) {
    return synced;
  }
  if (auto renamed = link_ops_->rename(new_link, options_.root_dir / kCurrent); !renamed) {
    return renamed;
  }
  return link_ops_->sync_directory(options_.root_dir);
}

Expected<Done> DirectoryChannel::remove(const PackageRef& package) {
  if (!is_valid_release_name(package.name)) {
    return invalid_name();
  }
  const auto running = running_package();
  if (!running) {
    return Unexpected{running.error()};
  }
  if (running.value() == package) {
    return make_error(Errc::invalid_argument, package.directory_name() + " is the current package");
  }
  const auto installed = is_present(package_dir(package));
  if (!installed) {
    return Unexpected{installed.error()};
  }
  return installed.value() ? discard(package) : Done{};
}

Expected<Done> DirectoryChannel::discard(const PackageRef& package) {
  // The switch away from this package may not have been synced yet.
  if (auto synced = link_ops_->sync_directory(options_.root_dir); !synced) {
    return synced;
  }
  // Take the final name away first, so an interrupted removal leaves no partial package.
  const auto cleared = clear_partial(options_.root_dir, package);
  if (!cleared) {
    return Unexpected{cleared.error()};
  }
  const auto& partial = cleared.value();
  if (auto renamed = link_ops_->rename(package_dir(package), partial); !renamed) {
    return renamed;
  }
  if (auto synced = link_ops_->sync_directory(versions_); !synced) {
    return synced;
  }
  return delete_tree(partial);
}

}  // namespace phm::runtime::channel
