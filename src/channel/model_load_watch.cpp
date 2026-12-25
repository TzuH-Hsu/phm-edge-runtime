// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/model_load_watch.hpp"

#include <algorithm>
#include <utility>

#include "channel/coordinator_state.hpp"

namespace phm::runtime::channel {

bool is_load_failure(ModelLoadOutcome outcome) {
  return outcome == ModelLoadOutcome::ambiguous ||
         outcome == ModelLoadOutcome::current_not_loadable;
}

Expected<ModelLoadDecision> ModelLoadWatch::evaluate(const health::ProbeData& probe) const {
  if (!probe.model_load || probe.model_load->result == health::ModelLoadResult::other) {
    return ModelLoadDecision{};
  }
  if (probe.model_load->result == health::ModelLoadResult::ok) {
    return ModelLoadDecision{.outcome = ModelLoadOutcome::loaded, .rollback = {}};
  }
  const auto outcome = judge(*probe.model_load);
  if (!outcome) {
    return Unexpected{outcome.error()};
  }
  if (outcome.value() != ModelLoadOutcome::rolled_back) {
    return ModelLoadDecision{.outcome = outcome.value(), .rollback = {}};
  }
  auto report = coordinator_.get().roll_back(channel_.get().name(), ResultCode::rolled_back_load);
  if (!report && report.error().code == Errc::not_found) {
    return ModelLoadDecision{.outcome = ModelLoadOutcome::current_not_loadable, .rollback = {}};
  }
  if (!report) {
    return Unexpected{report.error()};
  }
  return ModelLoadDecision{.outcome = ModelLoadOutcome::rolled_back,
                           .rollback = std::move(report).value()};
}

// What an unsupported report means for the current model. rolled_back: it has to be.
Expected<ModelLoadOutcome> ModelLoadWatch::judge(const health::ModelLoadReport& report) const {
  const auto& channels = store_.get().document().channels;
  const auto found = channels.find(channel_.get().name());
  if (found == channels.end() || found->second.current != report.version) {
    return ModelLoadOutcome::other_model;
  }
  const auto& record = found->second;
  if (report.artifact_id && record.current_artifact_id) {
    if (report.artifact_id != record.current_artifact_id) {
      return ModelLoadOutcome::other_model;
    }
  } else {
    // One side does not know the artifact, so the version alone has to do.
    const auto shared = is_version_shared(record);
    if (!shared) {
      return Unexpected{shared.error()};
    }
    if (shared.value()) {
      return ModelLoadOutcome::ambiguous;
    }
  }
  const bool has_other_safe = record.safe && !is_safe(record);
  return record.state == state::ChannelState::trial && has_other_safe && !is_condemned(record)
             ? ModelLoadOutcome::rolled_back
             : ModelLoadOutcome::current_not_loadable;
}

// Whether another model with the current version is or was on this device.
Expected<bool> ModelLoadWatch::is_version_shared(const state::ChannelRecord& record) const {
  const auto retained = channel_.get().retained_packages();
  if (!retained) {
    return Unexpected{retained.error()};
  }
  const auto has_version = [&](const PackageRef& package) {
    return package.version == record.current;
  };
  if (std::ranges::count_if(retained.value(), has_version) > 1) {
    return true;
  }
  return std::ranges::any_of(
      store_.get().document().blocklist, [&](const state::BlocklistEntry& entry) {
        return entry.channel == channel_.get().name() && entry.version == record.current &&
               entry.artifact_id != record.current_artifact_id;
      });
}

}  // namespace phm::runtime::channel
