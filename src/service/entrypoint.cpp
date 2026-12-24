// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/service/entrypoint.hpp"

#include <string>
#include <string_view>
#include <system_error>
#include <variant>

#include "compat/active_input.hpp"
#include "phm/runtime/verify/manifest_checks.hpp"
#include "verify/staged_files.hpp"

namespace phm::runtime::service {
namespace {

Unexpected<Error> invalid(const std::filesystem::path& path, std::string_view reason) {
  return make_error(Errc::parse_failed, path.string() + ": " + std::string{reason});
}

}  // namespace

Expected<ResolvedApplication> resolve_entrypoint(const std::filesystem::path& root_dir) {
  const auto manifest = compat::read_active_manifest({.name = "application",
                                                      .kind = ChannelKind::application,
                                                      .root_dir = root_dir});
  if (!manifest) {
    return Unexpected{manifest.error()};
  }
  if (!manifest.value()) {
    return make_error(Errc::not_found, (root_dir / "current").string() + " does not exist");
  }
  const auto& declared = *manifest.value();
  PackageRef package{.name = declared.name, .version = declared.version};
  const auto package_dir = root_dir / "versions" / package.directory_name();
  if (const auto check = verify::check_entrypoint(declared); check.is_final()) {
    return invalid(package_dir / "manifest.json", check.message);
  }
  // check_entrypoint accepts only an application manifest with a string.
  const auto& listed = std::get<verify::ApplicationFields>(declared.fields).entrypoint->text;
  auto program = package_dir / listed;
  const auto linked = verify::listed_path_has_symlink(package_dir, listed);
  if (!linked) {
    return Unexpected{linked.error()};
  }
  std::error_code error;
  if (linked.value() || !std::filesystem::is_regular_file(program, error)) {
    return invalid(program, "is missing, not a regular file, or behind a symbolic link");
  }
  return ResolvedApplication{
      .package = package, .package_dir = package_dir, .entrypoint = std::move(program)};
}

}  // namespace phm::runtime::service
