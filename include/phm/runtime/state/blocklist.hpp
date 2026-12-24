// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string_view>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/result_code.hpp"
#include "phm/runtime/state/state_document.hpp"
#include "phm/runtime/update/source.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::state {

// The packages that must not be installed again. Each function takes a document
// and leaves it unchanged; write the result with StateStore::update.
class Blocklist {
 public:
  // True for rolled_back_health, rolled_back_boot, rolled_back_manual,
  // rolled_back_load, rejected_signature, rejected_channel, rejected_manifest
  // and rejected_hash; false for every other code.
  [[nodiscard]] static bool blocks(ResultCode code);

  // Key: channel, artifact identifier and version, compared exactly.
  [[nodiscard]] static bool contains(const StateDocument& document, std::string_view channel,
                                     std::string_view artifact_id, const Version& version);

  // Adds an entry when blocks(code). Returns the document unchanged for other
  // codes and for a listed key.
  [[nodiscard]] static StateDocument add_for_result(StateDocument document,
                                                    std::string_view channel,
                                                    std::string_view artifact_id,
                                                    const Version& version, ResultCode code,
                                                    WallTime at);

  // Adds the frozen list of a target answer with the code "frozen", except the
  // keys that are listed already. Channels keep their state, also in trial.
  [[nodiscard]] static StateDocument add_frozen(StateDocument document,
                                                std::span<const update::FrozenVersion> frozen,
                                                WallTime at);
};

}  // namespace phm::runtime::state
