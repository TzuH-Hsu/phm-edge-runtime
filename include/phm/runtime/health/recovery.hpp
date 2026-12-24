// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/clock.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/health/health_monitor.hpp"

namespace phm::runtime::health {

// Explicit defaults support partial aggregate initialization.
// NOLINTBEGIN(readability-redundant-member-init)
struct RecoveryAction {
  enum class Kind : std::uint8_t {
    none,                 // nothing to do
    reload_model,         // send update.model_reload_signal to update.application_unit
    restart_application,  // restart update.application_unit
    roll_back,            // roll `channel` back to its safe version
  };
  Kind kind = Kind::none;
  std::string channel{};  // roll_back only; empty otherwise

  friend bool operator==(const RecoveryAction&, const RecoveryAction&) = default;
};

// A channel in trial, as recorded in the state file.
struct TrialChannel {
  std::string channel;
  ChannelKind kind = ChannelKind::model;
  WallTime switched_at{};           // when the channel entered switching
  std::uint32_t failure_count = 0;  // the channel's recorded failure count

  friend bool operator==(const TrialChannel&, const TrialChannel&) = default;
};

struct RecoveryState {
  std::vector<TrialChannel> in_trial{};           // empty: every channel runs its safe version
  std::uint32_t recovery_attempts = 0;            // consecutive failures; health.recovery_attempts
  bool application_stopped_incompatible = false;  // no retained version is compatible

  friend bool operator==(const RecoveryState&, const RecoveryState&) = default;
};

struct RecoveryDecision {
  RecoveryAction action{};
  RecoveryState next{};         // what the caller writes back before the action
  bool restart_warmup = false;  // call HealthMonitor::restart_warmup after the action

  friend bool operator==(const RecoveryDecision&, const RecoveryDecision&) = default;
};
// NOLINTEND(readability-redundant-member-init)

// Decides what to do about one health verdict: recover in place, and roll back
// only a channel in trial, only after enough consecutive failures. It performs
// nothing itself. Immutable after create(), so several threads can use it.
class RecoveryPolicy {
 public:
  // config_invalid when rollback_after_failures is 0.
  [[nodiscard]] static Expected<RecoveryPolicy> create(std::uint32_t rollback_after_failures);

  // The decision for one health check.
  [[nodiscard]] RecoveryDecision decide(const HealthVerdict& verdict,
                                        const RecoveryState& state) const;

  // roll_back for the most recently switched channel in trial when its
  // failure_count has reached rollback_after_failures; none otherwise, also
  // while the application is stopped as incompatible. Used by decide() and by
  // the boot sequence after restarts are counted.
  [[nodiscard]] RecoveryAction rollback_due(const RecoveryState& state) const;

  [[nodiscard]] std::uint32_t rollback_after_failures() const noexcept {
    return rollback_after_failures_;
  }

 private:
  explicit RecoveryPolicy(std::uint32_t rollback_after_failures)
      : rollback_after_failures_{rollback_after_failures} {}

  std::uint32_t rollback_after_failures_;
};

}  // namespace phm::runtime::health
