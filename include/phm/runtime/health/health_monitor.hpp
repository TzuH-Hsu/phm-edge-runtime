// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/clock.hpp"
#include "phm/runtime/config/settings.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/health/probe_data.hpp"
#include "phm/runtime/state/state_document.hpp"
#include "phm/runtime/state/state_store.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::health {

enum class ConditionKind : std::uint8_t {
  process_running,         // condition 1
  pipeline_activity,       // condition 2
  plausible_outputs,       // condition 3
  queue_writes,            // condition 4
  version_consistent,      // one per channel: "version_consistent:<channel>"
  combination_compatible,  // compatibility check of #56
  model_load,              // judged by #75, passed in CheckInput::external_unmet
};

// Explicit defaults support partial aggregate initialization.
// NOLINTBEGIN(readability-redundant-member-init)
struct Condition {
  ConditionKind kind = ConditionKind::process_running;
  std::string channel{};  // version_consistent only; empty otherwise

  friend bool operator==(const Condition&, const Condition&) = default;
};

// "process_running", ..., "version_consistent:app", "model_load".
[[nodiscard]] std::string to_string(const Condition& condition);
// Inverse of to_string; empty for any other text (also "version_consistent:").
[[nodiscard]] std::optional<Condition> parse_condition(std::string_view text);

struct HealthSettings {
  std::chrono::seconds check_interval{};      // update.health_check_interval_s
  std::chrono::seconds heartbeat_interval{};  // update.heartbeat_interval_s
  std::chrono::seconds warmup{};              // update.warmup_s
  std::uint32_t zero_run = 0;                 // update.health_zero_run
};

[[nodiscard]] HealthSettings health_settings_from(const config::UpdateSettings& settings);

// Done when both are > 0 and check_interval is heartbeat_interval times an
// integer >= 1; otherwise config_invalid with a message naming both keys and values.
[[nodiscard]] Expected<Done> validate_check_interval(std::chrono::seconds check_interval,
                                                     std::chrono::seconds heartbeat_interval);

// Judge the target while switching and the current version in all other states.
// In trial the new version already is current.
[[nodiscard]] std::optional<Version> judged_version(state::ChannelState state,
                                                    const std::optional<Version>& current,
                                                    const std::optional<Version>& target);

enum class WarmupTrigger : std::uint8_t {
  boot,
  application_restart,
  model_reload,
  switch_version,
  input_mapping_change,
};

// From the service manager (#80), read by the caller just before check().
struct ProcessObservation {
  bool running = false;             // the application unit is active and running
  std::uint32_t restart_count = 0;  // the unit's automatic restarts (systemd NRestarts)
};

struct ChannelConsistency {
  std::string channel;
  std::optional<Version> expected;  // judged_version() of the channel
  std::optional<Version> running;   // application from the probe, image from the system
  ChannelKind kind = ChannelKind::application;
  std::optional<std::string> expected_artifact_id{};  // Model only; from the judged version record.
};

struct TrialStatus {
  std::string channel;
  ChannelKind kind = ChannelKind::model;
  bool applied_recorded = false;
};

struct CheckInput {
  std::optional<ProbeData> probe;  // empty: read_probe() failed (caller logs the error)
  ProcessObservation process;
  std::vector<ChannelConsistency> channels;  // every configured channel
  bool combination_compatible = true;        // result of compat::check_compatibility (#56)
  std::vector<Condition> external_unmet;     // e.g. a model load failure
  std::optional<std::uint64_t> last_observed_queue_write_failures_total{};
};

enum class CheckPhase : std::uint8_t {
  waiting_for_sampling,  // warm-up has not started: only condition 1 judged
  warming_up,            // nothing judged
  judged,                // every condition judged
};

// The public verdict is a value passed between the monitor, store and caller.
// NOLINTBEGIN(misc-non-private-member-variables-in-classes)
struct HealthVerdict {
  CheckPhase phase = CheckPhase::waiting_for_sampling;
  bool healthy = true;                 // unmet.empty()
  std::vector<Condition> unmet;        // in ConditionKind order, then channel order
  std::uint32_t unexpected_exits = 0;  // since the previous check that judged condition 1
  std::uint32_t failures = 0;          // healthy: 0; otherwise max(1, unexpected_exits)

  std::optional<std::uint64_t> last_observed_queue_write_failures_total{};
  std::optional<InferenceSkip> sensor_skip{};  // A qualifying skip to log.

  // A passing health check: judged and healthy.
  [[nodiscard]] bool passed() const noexcept { return phase == CheckPhase::judged && healthy; }
  [[nodiscard]] bool has_unmet(ConditionKind kind) const noexcept;

  friend bool operator==(const HealthVerdict&, const HealthVerdict&) = default;
};

// NOLINTEND(misc-non-private-member-variables-in-classes)
// NOLINTEND(readability-redundant-member-init)

// Implemented by the supervisor to mark the boot slot and record the result.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class HealthResultSink {
 public:
  virtual ~HealthResultSink() = default;
  [[nodiscard]] virtual Expected<Done> mark_slot_good(const std::string& channel) = 0;
  [[nodiscard]] virtual Expected<Done> record_applied(const std::string& channel) = 0;
};

// One per supervisor run, that is one per boot. Not thread-safe.
class HealthMonitor {
 public:
  // config_invalid when validate_check_interval fails or zero_run / warmup is 0.
  [[nodiscard]] static Expected<HealthMonitor> create(const HealthSettings& settings,
                                                      HealthResultSink& sink, const Clock& clock);

  HealthMonitor(HealthMonitor&&) noexcept = default;
  HealthMonitor& operator=(HealthMonitor&&) noexcept = default;
  HealthMonitor(const HealthMonitor&) = delete;
  HealthMonitor& operator=(const HealthMonitor&) = delete;
  ~HealthMonitor() = default;

  // Back to waiting_for_sampling. create() starts as after WarmupTrigger::boot.
  void restart_warmup(WarmupTrigger trigger);

  // Judges one check without persistence. Use check_and_store for durable checks.
  [[nodiscard]] HealthVerdict check(const CheckInput& input);

  // Reads the queue baseline and writes the verdict under the store lock.
  // Use only the returned durable verdict for recovery and trial confirmation.
  // If a candidate is visible but unsynced, the next call must use the same store.
  // It retries that verdict before considering a new observation. Pair that retry
  // with the original trial snapshot and finish it before processing new triggers.
  [[nodiscard]] Expected<HealthVerdict> check_and_store(const CheckInput& input,
                                                        state::StateStore& store);

  // After a passing check: on the first passing check of this boot, mark_slot_good
  // for every image channel in trial; then record_applied for every channel in
  // trial without applied_recorded. Stops at the first error and returns it;
  // the next passing check retries what is left.
  [[nodiscard]] Expected<Done> confirm_trial(const HealthVerdict& verdict,
                                             const std::vector<TrialStatus>& in_trial);

  [[nodiscard]] CheckPhase phase() const noexcept;

 private:
  HealthMonitor(const HealthSettings& settings, HealthResultSink& sink, const Clock& clock);

  struct Progress {
    CheckPhase phase = CheckPhase::waiting_for_sampling;
    std::chrono::steady_clock::time_point warmup_start;
    WallTime warmup_wall_start;
    std::chrono::duration<double> warmup_length{};
    std::optional<std::uint32_t> restart_baseline;
    bool observed_probe = false;
    std::optional<WallTime> last_binding_switch;
  };

  struct PendingCheck {
    state::StateStore* store;
    Progress progress;
    HealthVerdict verdict;
    std::optional<state::StateDocument> candidate;
  };

  static void reset_warmup(Progress& progress);
  void advance_phase(Progress& progress, const std::optional<ProbeData>& probe, WallTime now) const;
  [[nodiscard]] HealthVerdict evaluate(Progress& progress, const CheckInput& input,
                                       const std::optional<std::uint64_t>& queue_baseline,
                                       const state::StateDocument* locked_state = nullptr) const;
  [[nodiscard]] Expected<HealthVerdict> retry_commit(state::StateStore& store,
                                                     PendingCheck& pending);

  HealthSettings settings_;
  HealthResultSink* sink_;
  const Clock* clock_;
  Progress progress_;
  std::optional<PendingCheck> pending_;
  std::set<std::string> slots_marked_this_boot_;
};

}  // namespace phm::runtime::health
