// SPDX-License-Identifier: Apache-2.0
#include "wall_time_json.hpp"

#include <nlohmann/json.hpp>
#include <string>

namespace phm::runtime::health {

std::optional<WallTime> read_json_wall_time(const nlohmann::json& value) {
  if (const auto* text = value.get_ptr<const std::string*>(); text != nullptr) {
    return parse_wall_time(*text);
  }
  return std::nullopt;
}

}  // namespace phm::runtime::health
