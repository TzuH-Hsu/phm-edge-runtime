// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "phm/runtime/compat/compatibility.hpp"
#include "phm/runtime/config/settings.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/package_ref.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::channel {

// Directory channel name -> package; empty when nothing is installed.
using PackageCombination = std::map<std::string, std::optional<PackageRef>, std::less<>>;

// Decides whether installed packages work together. Tests replace it.
// Preserve the interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class CombinationCheck {
 public:
  virtual ~CombinationCheck() = default;
  [[nodiscard]] virtual Expected<compat::CompatibilityReport> check(
      const PackageCombination& packages) = 0;
};

// Reads the manifests of the installed packages. The image version is fixed: the
// running image changes only with a reboot.
class ManifestCombinationCheck final : public CombinationCheck {
 public:
  ManifestCombinationCheck(std::vector<config::ChannelSettings> channels, Version image_version);

  // invalid_argument: a channel that is not a configured directory channel.
  // Other errors: a manifest that cannot be read or names another package.
  [[nodiscard]] Expected<compat::CompatibilityReport> check(
      const PackageCombination& packages) override;

 private:
  std::vector<config::ChannelSettings> channels_;
  Version image_version_;
};

}  // namespace phm::runtime::channel
