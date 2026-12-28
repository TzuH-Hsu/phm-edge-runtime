// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace phm::runtime {

enum class ResultCode : std::uint8_t {
  applied,
  confirmed,
  rejected_signature,
  rejected_channel,
  rejected_manifest,
  rejected_hash,
  rejected_downgrade,
  rejected_blacklisted,
  rejected_upgrade_path,
  rejected_incompatible,
  rolled_back_health,
  rolled_back_boot,
  rolled_back_dependency,
  rolled_back_manual,
  rolled_back_load,
  rolled_back,
  rejected_unavailable,
};

// The exact strings of the result-code table above; equal to the enumerator names.
[[nodiscard]] std::string_view to_string(ResultCode code);
[[nodiscard]] std::optional<ResultCode> parse_result_code(std::string_view text);
// Every code except applied.
[[nodiscard]] bool is_final(ResultCode code);

}  // namespace phm::runtime
