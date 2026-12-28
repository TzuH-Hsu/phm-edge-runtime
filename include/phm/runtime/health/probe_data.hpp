// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "phm/runtime/clock.hpp"

namespace phm::runtime::health {

struct ProbeData {
  std::int64_t format_version = 0;
  // Explicit default supports partial aggregate initialization.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  WallTime written_at{};
};

}  // namespace phm::runtime::health
