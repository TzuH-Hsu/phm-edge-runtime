// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/error.hpp"

#include <array>
#include <string_view>
#include <type_traits>

namespace phm::runtime {
namespace {
using namespace std::string_view_literals;

constexpr std::array names{
    "invalid_argument"sv, "config_missing"sv, "config_invalid"sv,     "not_found"sv,
    "io_failed"sv,        "parse_failed"sv,   "unsupported_format"sv, "external_command_failed"sv,
    "network_failed"sv,   "busy"sv,           "edge_not_active"sv,
};
}  // namespace

std::string_view to_string(Errc code) {
  const auto index = static_cast<std::underlying_type_t<Errc>>(code);
  return index < names.size() ? names.at(index) : std::string_view{};
}

}  // namespace phm::runtime
