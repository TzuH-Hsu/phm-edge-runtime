// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <optional>

#include "phm/runtime/channel/directory_channel.hpp"
#include "phm/runtime/channel/switch_coordinator.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/health/probe_data.hpp"
#include "phm/runtime/state/state_store.hpp"

namespace phm::runtime::channel {

enum class ModelLoadOutcome : std::uint8_t {
  no_report,             // no model_load member, or a result this reader does not know
  loaded,                // result "ok"
  other_model,           // the report is about a model that is not current: ignored
  ambiguous,             // the report has no artifact ID, and more than one model had this version
  current_not_loadable,  // the current model cannot be loaded and is not rolled back
  rolled_back,           // the model in trial failed to load; see the coordinator's report
};

// True when the caller has to pass ConditionKind::model_load in
// CheckInput::external_unmet: the device has no model it can use for sure.
[[nodiscard]] bool is_load_failure(ModelLoadOutcome outcome);

struct ModelLoadDecision {
  ModelLoadOutcome outcome = ModelLoadOutcome::no_report;
  std::optional<CoordinatorReport> rollback;  // rolled_back only
};

// Rolls a model back that the application cannot load, on its first report.
//
// Only a model in trial with another safe model to return to is rolled back. A
// failure of the model the device fell back to stays a health condition,
// because one more rollback would leave no model. One per model channel. Keeps
// no state between calls. Not thread-safe.
class ModelLoadWatch {
 public:
  ModelLoadWatch(const DirectoryChannel& model_channel, const state::StateStore& store,
                 SwitchCoordinator& coordinator)
      : channel_{model_channel}, store_{store}, coordinator_{coordinator} {}

  // Call it after each read of the probe and before HealthMonitor::check. Errors
  // are those of SwitchCoordinator::roll_back; call its ensure_compatible() then.
  [[nodiscard]] Expected<ModelLoadDecision> evaluate(const health::ProbeData& probe) const;

 private:
  [[nodiscard]] Expected<ModelLoadOutcome> judge(const health::ModelLoadReport& report) const;
  [[nodiscard]] Expected<bool> is_version_shared(const state::ChannelRecord& record) const;

  std::reference_wrapper<const DirectoryChannel> channel_;
  std::reference_wrapper<const state::StateStore> store_;
  std::reference_wrapper<SwitchCoordinator> coordinator_;
};

}  // namespace phm::runtime::channel
