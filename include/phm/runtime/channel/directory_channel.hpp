// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/package_ref.hpp"
#include "phm/runtime/update/channel.hpp"

namespace phm::runtime::channel {

// The steps that make a switch durable. Tests replace it to record the calls
// and to stop at any of them.
// Preserve the interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class LinkOps {
 public:
  virtual ~LinkOps() = default;
  // Copies a regular file to the new file `to`, sets its mode, and syncs it.
  [[nodiscard]] virtual Expected<Done> copy_file(const std::filesystem::path& from,
                                                 const std::filesystem::path& to,
                                                 std::filesystem::perms mode) = 0;
  // symlink(2): link -> target. target is stored as given (relative).
  [[nodiscard]] virtual Expected<Done> create_symlink(const std::filesystem::path& target,
                                                      const std::filesystem::path& link) = 0;
  // rename(2): atomically replaces `to` with `from`.
  [[nodiscard]] virtual Expected<Done> rename(const std::filesystem::path& from,
                                              const std::filesystem::path& to) = 0;
  // open(dir, O_DIRECTORY | O_RDONLY), fsync(2), close.
  [[nodiscard]] virtual Expected<Done> sync_directory(const std::filesystem::path& dir) = 0;
};

[[nodiscard]] std::unique_ptr<LinkOps> make_posix_link_ops();

struct DirectoryChannelOptions {
  std::string name;                   // update.channels[].name
  ChannelKind kind;                   // application or model; image is invalid_argument
  std::filesystem::path root_dir;     // update.channels[].root_dir
  std::filesystem::path staging_dir;  // update.staging_dir
};

// One application or model channel on disk:
//
//   <root_dir>/versions/<name>-<version>/   manifest.json, manifest.json.sig, listed files
//   <root_dir>/current -> versions/<name>-<version>
//
// <root_dir>/.partial/ and <root_dir>/.current.new are temporary. Everything in
// versions/ is a package: a directory moves there only when it is complete.
//
// The caller verifies a staged package before switch_to() and an installed one
// (SignatureVerifier::verify_installed) before switching to it again. It holds
// the StagingLock during switch_to(), records the target before the call, and
// removes the staged copy after success. One thread of one process owns a channel.
class DirectoryChannel final : public update::Channel {
 public:
  // root_dir must be an existing directory on the file system of staging_dir,
  // else config_invalid. Creates versions/ and removes temporary entries that
  // an interrupted call left behind.
  [[nodiscard]] static Expected<std::unique_ptr<DirectoryChannel>> open(
      DirectoryChannelOptions options, std::unique_ptr<LinkOps> link_ops = make_posix_link_ops());

  [[nodiscard]] const std::string& name() const override;
  [[nodiscard]] ChannelKind kind() const override;

  // Copies the staged package into versions/ and points current at it. Files get
  // the mode that an application manifest lists, all others are 0644. It
  // replaces an installed copy, which may be damaged or signed by a retired
  // key, unless that is the current package. Without a staged copy it uses the
  // installed one. A failure before current is replaced leaves the old link in
  // place. If the directory sync after the replacement fails, the result is
  // io_failed and the new link is visible, but may not survive a power loss.
  // In both cases the same call can be repeated, also after a restart.
  // not_found: neither staged nor installed. parse_failed: the package or
  // current is not what its name says. invalid_argument: a package with this
  // name and version but another manifest is installed.
  [[nodiscard]] Expected<Done> switch_to(const PackageRef& staged) override;
  // The first half of switch_to(): leaves current as it is. Verify the installed
  // copy, then select it with roll_back_to().
  [[nodiscard]] Expected<Done> install(const PackageRef& package);
  // Points current at an installed package, with the same failure rules.
  [[nodiscard]] Expected<Done> roll_back_to(const PackageRef& safe) override;
  // Deletes an installed package; invalid_argument for the current one.
  // Deleting an absent package succeeds.
  [[nodiscard]] Expected<Done> remove(const PackageRef& package) override;
  // The package current points at; empty when there is no current link.
  [[nodiscard]] Expected<std::optional<PackageRef>> running_package() const override;

  // The packages in versions/, from the highest version to the lowest, then by
  // name. Entries whose name is not a package directory name are left out.
  [[nodiscard]] Expected<std::vector<PackageRef>> retained_packages() const;

  // <root_dir>/versions/<name>-<version>, whether or not it exists.
  [[nodiscard]] std::filesystem::path package_dir(const PackageRef& package) const;

 private:
  DirectoryChannel(DirectoryChannelOptions options, std::unique_ptr<LinkOps> link_ops);

  // Deletes an installed package that is not current.
  [[nodiscard]] Expected<Done> discard(const PackageRef& package);
  [[nodiscard]] Expected<Done> point_current_at(const PackageRef& package);

  DirectoryChannelOptions options_;
  std::unique_ptr<LinkOps> link_ops_;
  std::filesystem::path versions_;
};

}  // namespace phm::runtime::channel
