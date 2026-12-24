// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/result_code.hpp"
#include "phm/runtime/state/state_document.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::state {

struct NewResult {
  std::string channel;
  std::string artifact_id;  // empty for a shipped version
  Version version;
  ResultCode code = ResultCode::applied;
  // "frozen" for rolled_back. "local_copy" for a rejected_manifest that only
  // concerns the installed copy; do not block that package. Empty otherwise.
  // Explicit default supports partial aggregate initialization.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::optional<std::string> detail{};
};

// The results the server has not acknowledged yet, in the order they happened.
// Each function takes a document; write the result with StateStore::update,
// together with the state change that the result reports.
class ResultLog {
 public:
  // Appends a record with the next result ID. Earlier records stay, also for the
  // same version. invalid_argument: the detail does not match the code.
  [[nodiscard]] static Expected<StateDocument> append(StateDocument document, NewResult result,
                                                      WallTime at);

  // Drops the records up to this ID. An ID not above the stored acknowledgement
  // changes nothing, and neither does one that was never issued.
  [[nodiscard]] static StateDocument acknowledge(StateDocument document,
                                                 std::uint64_t acknowledged_result_id);
};

}  // namespace phm::runtime::state
