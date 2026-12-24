// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/health/recovery.hpp"

#include <algorithm>
#include <limits>
#include <ranges>
#include <utility>

namespace phm::runtime::health {
namespace {

std::uint32_t add_saturated(std::uint32_t count, std::uint32_t more) {
  return count + std::min(more, std::numeric_limits<std::uint32_t>::max() - count);
}

void set_failure_counts(RecoveryState& state, std::uint32_t count) {
  for (auto& channel : state.in_trial) {
    channel.failure_count = count;
  }
}

}  // namespace

Expected<RecoveryPolicy> RecoveryPolicy::create(std::uint32_t rollback_after_failures) {
  if (rollback_after_failures == 0) {
    return make_error(Errc::config_invalid, "update.rollback_after_failures must be at least 1");
  }
  return RecoveryPolicy{rollback_after_failures};
}

RecoveryDecision RecoveryPolicy::decide(const HealthVerdict& verdict,
                                        const RecoveryState& state) const {
  RecoveryDecision decision{.next = state};
  if (verdict.passed()) {
    set_failure_counts(decision.next, 0);
    decision.next.recovery_attempts = 0;
    return decision;
  }
  // A restart cannot help an application that no retained version works with.
  if (verdict.healthy || verdict.phase == CheckPhase::warming_up ||
      state.application_stopped_incompatible) {
    return decision;
  }

  // Nothing tells which channel is at fault, so every channel in trial counts.
  for (auto& channel : decision.next.in_trial) {
    channel.failure_count = add_saturated(channel.failure_count, verdict.failures);
  }
  decision.next.recovery_attempts =
      add_saturated(decision.next.recovery_attempts, verdict.failures);
  decision.restart_warmup = true;

  decision.action = rollback_due(decision.next);
  if (decision.action.kind == RecoveryAction::Kind::roll_back) {
    std::erase_if(decision.next.in_trial, [&](const TrialChannel& channel) {
      return channel.channel == decision.action.channel;
    });
    // The other channels get a full count of their own before they roll back.
    set_failure_counts(decision.next, 0);
    return decision;
  }
  decision.action.kind = verdict.has_unmet(ConditionKind::plausible_outputs)
                             ? RecoveryAction::Kind::reload_model
                             : RecoveryAction::Kind::restart_application;
  return decision;
}

RecoveryAction RecoveryPolicy::rollback_due(const RecoveryState& state) const {
  if (state.in_trial.empty() || state.application_stopped_incompatible) {
    return {};
  }
  // max_element returns the first maximum; from the back that is the later entry.
  const auto latest = std::ranges::max_element(
      std::views::reverse(state.in_trial),
      [](const TrialChannel& a, const TrialChannel& b) { return a.switched_at < b.switched_at; });
  if (latest->failure_count < rollback_after_failures_) {
    return {};
  }
  return {.kind = RecoveryAction::Kind::roll_back, .channel = latest->channel};
}

}  // namespace phm::runtime::health
