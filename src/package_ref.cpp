// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/package_ref.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace phm::runtime {
namespace {

// Leaves room in a 255-byte path component for "-" and the longest version.
constexpr std::size_t kMaxNameLength = 222;

constexpr bool is_name_character(char character) {
  return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
         (character >= '0' && character <= '9') || character == '.' || character == '_' ||
         character == '-';
}

}  // namespace

bool is_valid_release_name(std::string_view name) {
  return !name.empty() && name.size() <= kMaxNameLength && name != "." && name != ".." &&
         std::ranges::all_of(name, is_name_character);
}

std::string PackageRef::directory_name() const { return name + '-' + version.to_string(); }

std::optional<PackageRef> PackageRef::parse_directory_name(std::string_view text) {
  const auto separator = text.rfind('-');  // a version contains no '-'
  if (separator == std::string_view::npos) {
    return std::nullopt;
  }
  const auto name = text.substr(0, separator);
  const auto version = Version::parse(text.substr(separator + 1));
  if (!version || !is_valid_release_name(name)) {
    return std::nullopt;
  }
  return PackageRef{.name = std::string{name}, .version = *version};
}

}  // namespace phm::runtime
