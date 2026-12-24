// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/service/validation.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace phm::runtime::service {

bool is_valid_unit_name(std::string_view unit) {
  constexpr std::string_view kSuffix = ".service";
  constexpr auto kAllowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:_.@-";
  return unit.size() > kSuffix.size() && unit.size() <= 255 && !unit.starts_with('-') &&
         unit.ends_with(kSuffix) && unit.find_first_not_of(kAllowed) == std::string_view::npos;
}

bool is_valid_signal_name(std::string_view signal) {
  constexpr std::array<std::string_view, 7> kAllowed{
      "SIGHUP", "SIGINT", "SIGQUIT", "SIGUSR1", "SIGUSR2", "SIGTERM", "SIGWINCH",
  };
  return std::ranges::find(kAllowed, signal) != kAllowed.end();
}

}  // namespace phm::runtime::service
