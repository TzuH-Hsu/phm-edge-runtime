// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/version.hpp"

#include <charconv>
#include <cstdint>
#include <system_error>

namespace phm::runtime {
namespace {

bool parse_part(std::string_view text, std::uint32_t& value) {
  if (text.empty() || (text.size() > 1 && text.front() == '0')) {
    return false;
  }
  const auto* end =
      text.data() + text.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  // The end pointer bounds the input; from_chars does not require a terminator.
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
  const auto result = std::from_chars(text.data(), end, value);
  return result.ec == std::errc{} && result.ptr == end;
}

}  // namespace

std::optional<Version> Version::parse(std::string_view text) {
  const auto first = text.find('.');
  if (first == std::string_view::npos) {
    return std::nullopt;
  }
  const auto second = text.find('.', first + 1);
  if (second == std::string_view::npos) {
    return std::nullopt;
  }
  Version version;
  if (!parse_part(text.substr(0, first), version.major) ||
      !parse_part(text.substr(first + 1, second - first - 1), version.minor) ||
      !parse_part(text.substr(second + 1), version.patch)) {
    return std::nullopt;
  }
  return version;
}

std::string Version::to_string() const {
  return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
}

}  // namespace phm::runtime
