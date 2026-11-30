// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "phm/runtime/error.hpp"
#include "phm/runtime/health/probe_data.hpp"

namespace phm::runtime::update {

// Supplies health probe snapshots for use by the update runtime.
class HealthCheck {
 public:
  virtual ~HealthCheck() = default;
  [[nodiscard]] virtual Expected<health::ProbeData> read_probe() = 0;
};

}  // namespace phm::runtime::update
