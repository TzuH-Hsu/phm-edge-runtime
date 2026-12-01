// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/result_code.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::state {

struct ResultRecord {
  std::uint64_t id = 0;  // device-wide sequence, starts at 1
  std::string channel;
  std::string artifact_id;  // empty for a shipped version
  Version version;
  ResultCode code = ResultCode::applied;
  std::optional<std::string> detail;  // "frozen" for rolled_back, otherwise empty
  // Explicit default supports partial aggregate initialization.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  WallTime at{};

  friend bool operator==(const ResultRecord&, const ResultRecord&) = default;
};

}  // namespace phm::runtime::state
