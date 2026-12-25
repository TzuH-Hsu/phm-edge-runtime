// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>

#include "phm/runtime/config/settings.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/package_ref.hpp"
#include "phm/runtime/verify/manifest.hpp"

namespace phm::runtime::compat {

// The manifest of the package that the channel's current link selects; empty
// when there is no current link. The manifest names the package's directory.
[[nodiscard]] Expected<std::optional<verify::Manifest>> read_active_manifest(
    const config::ChannelSettings& channel);

// The manifest of one installed package, current or not.
[[nodiscard]] Expected<verify::Manifest> read_package_manifest(
    const config::ChannelSettings& channel, const PackageRef& package);

}  // namespace phm::runtime::compat
