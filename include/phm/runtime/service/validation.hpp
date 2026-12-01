// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

namespace phm::runtime::service {

// Validates the unit name accepted by the application service settings.
[[nodiscard]] bool is_valid_unit_name(std::string_view unit);

// Validates the signal accepted by the model reload settings.
[[nodiscard]] bool is_valid_signal_name(std::string_view signal);

}  // namespace phm::runtime::service
