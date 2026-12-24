// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>

#include "phm/runtime/error.hpp"
#include "phm/runtime/package_ref.hpp"

namespace phm::runtime::service {

// One application package, fixed for the whole start.
struct ResolvedApplication {
  PackageRef package;
  std::filesystem::path package_dir;  // <root_dir>/versions/<name>-<version>
  std::filesystem::path entrypoint;   // the program, inside package_dir
};

// Reads the current link of the application channel once and finds the program
// of the package it selects. The returned paths do not go through the link, so
// a later switch does not mix two packages.
//
// not_found: no current link, package or manifest. parse_failed: the link, the
// manifest or its entrypoint is not valid, or the program is missing, not a
// regular file, or reached through a symbolic link. The signature is not
// checked here; the supervisor checks it before the start.
[[nodiscard]] Expected<ResolvedApplication> resolve_entrypoint(
    const std::filesystem::path& root_dir);

}  // namespace phm::runtime::service
