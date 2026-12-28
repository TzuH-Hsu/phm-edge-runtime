// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace phm::runtime {

struct Version {
  // Keep the version parts available for aggregate initialization.
  // NOLINTBEGIN(misc-non-private-member-variables-in-classes)
  std::uint32_t major = 0;
  std::uint32_t minor = 0;
  std::uint32_t patch = 0;
  // NOLINTEND(misc-non-private-member-variables-in-classes)

  // "MAJOR.MINOR.PATCH": three decimal parts, no sign, no leading zeros except
  // "0", no pre-release or build metadata, no whitespace, each part <= 4294967295.
  [[nodiscard]] static std::optional<Version> parse(std::string_view text);
  [[nodiscard]] std::string to_string() const;

  friend auto operator<=>(const Version&, const Version&) = default;
  friend bool operator==(const Version&, const Version&) = default;
};

}  // namespace phm::runtime
