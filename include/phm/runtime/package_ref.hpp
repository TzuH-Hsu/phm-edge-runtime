// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <optional>
#include <string>
#include <string_view>

#include "phm/runtime/version.hpp"

namespace phm::runtime {

// True for a signed release name that can be used as a path component: ASCII
// letters, digits, '.', '_' and '-', neither "." nor "..", 1 to 222 bytes.
[[nodiscard]] bool is_valid_release_name(std::string_view name);

// Identifies an installed package within a channel. Versions are comparable
// only between packages with the same name.
struct PackageRef {
  // Keep the parts available for aggregate initialization.
  // NOLINTBEGIN(misc-non-private-member-variables-in-classes)
  std::string name;  // the signed release name
  Version version;
  // NOLINTEND(misc-non-private-member-variables-in-classes)

  // "<name>-<MAJOR.MINOR.PATCH>", the package's directory under versions/.
  [[nodiscard]] std::string directory_name() const;
  // The inverse of directory_name(). Empty when the text is not such a name. A
  // directory name is a claim: confirm it against the package's manifest.
  [[nodiscard]] static std::optional<PackageRef> parse_directory_name(std::string_view text);

  friend auto operator<=>(const PackageRef&, const PackageRef&) = default;
  friend bool operator==(const PackageRef&, const PackageRef&) = default;
};

}  // namespace phm::runtime
