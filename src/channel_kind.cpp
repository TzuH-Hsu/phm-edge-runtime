// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel_kind.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <type_traits>

namespace phm::runtime {
namespace {
using namespace std::string_view_literals;

constexpr std::array names{
    "image"sv,
    "application"sv,
    "model"sv,
};
}  // namespace

std::string_view to_string(ChannelKind code) {
  const auto index = static_cast<std::underlying_type_t<ChannelKind>>(code);
  return index < names.size() ? names.at(index) : std::string_view{};
}

std::optional<ChannelKind> parse_channel_kind(std::string_view text) {
  const auto found = std::ranges::find(names, text);
  if (found == names.end()) {
    return std::nullopt;
  }
  return static_cast<ChannelKind>(found - names.begin());
}

}  // namespace phm::runtime
