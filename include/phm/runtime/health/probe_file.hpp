// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>

#include "phm/runtime/error.hpp"
#include "phm/runtime/health/probe_data.hpp"
#include "phm/runtime/update/health_check.hpp"

namespace phm::runtime::health {

// Reads the configured update.probe_file afresh on every call.
class ProbeFile final : public update::HealthCheck {
 public:
  explicit ProbeFile(std::filesystem::path probe_file);

  // Returns not_found for an absent file, io_failed for an open or read
  // error, or an error from parse_probe_data. The message includes the path.
  [[nodiscard]] Expected<ProbeData> read_probe() override;

 private:
  std::filesystem::path probe_file_;
};

}  // namespace phm::runtime::health
