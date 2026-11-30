// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <nlohmann/json_fwd.hpp>
#include <optional>

#include "phm/runtime/clock.hpp"

namespace phm::runtime::health {

[[nodiscard]] std::optional<WallTime> read_json_wall_time(const nlohmann::json& value);

}  // namespace phm::runtime::health
