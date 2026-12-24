// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/result_code.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <string_view>
#include <type_traits>

namespace phm::runtime {
namespace {
using namespace std::string_view_literals;

constexpr std::array names{
    "applied"sv,
    "confirmed"sv,
    "rejected_signature"sv,
    "rejected_channel"sv,
    "rejected_manifest"sv,
    "rejected_hash"sv,
    "rejected_downgrade"sv,
    "rejected_blacklisted"sv,
    "rejected_upgrade_path"sv,
    "rejected_incompatible"sv,
    "rolled_back_health"sv,
    "rolled_back_boot"sv,
    "rolled_back_dependency"sv,
    "rolled_back_manual"sv,
    "rolled_back_load"sv,
    "rolled_back"sv,
    "rejected_unavailable"sv,
};
}  // namespace

std::string_view to_string(ResultCode code) {
  const auto index = static_cast<std::underlying_type_t<ResultCode>>(code);
  return index < names.size() ? names.at(index) : std::string_view{};
}

std::optional<ResultCode> parse_result_code(std::string_view text) {
  const auto index = std::ranges::distance(names.begin(), std::ranges::find(names, text));
  if (index == std::ssize(names)) {
    return std::nullopt;
  }
  return static_cast<ResultCode>(index);
}

bool is_final(ResultCode code) { return code != ResultCode::applied; }

}  // namespace phm::runtime
