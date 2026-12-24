// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/health/health_monitor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

namespace phm::runtime::health {
namespace {

using Seconds = std::chrono::duration<double>;
using enum ConditionKind;

constexpr std::array kConditionNames{
    std::pair{process_running, std::string_view{"process_running"}},
    std::pair{pipeline_activity, std::string_view{"pipeline_activity"}},
    std::pair{plausible_outputs, std::string_view{"plausible_outputs"}},
    std::pair{queue_writes, std::string_view{"queue_writes"}},
    std::pair{combination_compatible, std::string_view{"combination_compatible"}},
    std::pair{model_load, std::string_view{"model_load"}},
};
constexpr std::string_view kVersionPrefix = "version_consistent:";

bool recent(const std::optional<WallTime>& at, WallTime now, Seconds interval) {
  using Milliseconds = std::chrono::duration<double, std::milli>;
  return at &&
         Milliseconds{now.time_since_epoch()} - Milliseconds{at->time_since_epoch()} <= interval;
}

bool valid_active_sampling(const ProbeData& probe) {
  return probe.sampling_active && probe.sampling_started != false && probe.sampling_stopped != true;
}

bool deliberate_stop(const ProbeData& probe) {
  return !probe.sampling_active && probe.sampling_stopped == true;
}

std::optional<InferenceSkip> qualifying_skip(const ProbeData& probe, WallTime now,
                                             WallTime warmup_start, Seconds interval) {
  if (!valid_active_sampling(probe) || !probe.model || !probe.inference_skip ||
      probe.malformed_inference_skip) {
    return std::nullopt;
  }
  const auto at = probe.inference_skip->at;
  if (at < warmup_start || at > now || !recent(at, now, interval) ||
      (probe.last_inference_at && at <= *probe.last_inference_at)) {
    return std::nullopt;
  }
  return probe.inference_skip;
}

bool pipeline_is_active(const ProbeData& probe, WallTime now, Seconds interval, bool skipped) {
  if (deliberate_stop(probe)) {
    return true;
  }
  if (!valid_active_sampling(probe) || !recent(probe.last_reading_at, now, interval)) {
    return false;
  }
  return !probe.model || skipped ||
         (recent(probe.last_feature_at, now, interval) &&
          recent(probe.last_inference_at, now, std::max(interval, probe.model->stride)));
}

bool output_is_plausible(const InferenceOutput& output, const OutputRange& range) {
  if (output.empty() || !std::ranges::all_of(output, [](const auto& value) {
        return value && std::isfinite(*value);
      })) {
    return false;
  }
  const auto score = output.front();
  return (!range.min || score >= range.min) && (!range.max || score <= range.max);
}

bool outputs_are_plausible(const ProbeData& probe, const ModelTiming& model,
                           std::uint32_t threshold) {
  if (!model.output_range || probe.recent_outputs.empty()) {
    return false;
  }
  const auto& range = *model.output_range;
  std::uint64_t trailing_zeros = 0;
  for (const auto& output : probe.recent_outputs) {
    if (!output_is_plausible(output, range)) {
      return false;
    }
    const bool all_zero =
        std::ranges::all_of(output, [](const auto& value) { return value == 0.0; });
    trailing_zeros = all_zero ? trailing_zeros + 1 : 0;
  }
  const bool history_contains_nonzero = trailing_zeros < probe.recent_outputs.size();
  const auto count = probe.consecutive_zero_outputs;
  if (count &&
      (*count < trailing_zeros || (history_contains_nonzero && *count != trailing_zeros))) {
    return false;
  }
  if (range.min || range.max) {
    return true;
  }
  if (count) {
    return *count < threshold;
  }
  return history_contains_nonzero && trailing_zeros < threshold;
}

void check_probe(HealthVerdict& verdict, const ProbeData& probe, WallTime now,
                 WallTime warmup_start, const HealthSettings& settings) {
  const auto interval = settings.check_interval;
  verdict.sensor_skip = qualifying_skip(probe, now, warmup_start, interval);
  if (!pipeline_is_active(probe, now, interval, verdict.sensor_skip.has_value())) {
    verdict.unmet.push_back({.kind = pipeline_activity});
  }
  if (probe.model && !deliberate_stop(probe) && !verdict.sensor_skip &&
      !outputs_are_plausible(probe, *probe.model, settings.zero_run)) {
    verdict.unmet.push_back({.kind = plausible_outputs});
  }
  const auto count = probe.queue_write_failures_total;
  const auto previous = verdict.last_observed_queue_write_failures_total;
  const bool failed_result = probe.last_queue_write_result == QueueWriteResult::failed;
  if (probe.malformed_queue_evidence || !count || (previous && count < previous) ||
      (failed_result && (*count == 0 || !probe.last_queue_write_failure_at))) {
    verdict.unmet.push_back({.kind = queue_writes});
    return;
  }

  verdict.last_observed_queue_write_failures_total = count;
  const auto failure_at = probe.last_queue_write_failure_at;
  if ((previous && count > previous) ||
      (failure_at && *failure_at <= now && recent(failure_at, now, interval))) {
    verdict.unmet.push_back({.kind = queue_writes});
  }
}

bool channel_is_consistent(const ChannelConsistency& channel,
                           const std::optional<ProbeData>& probe) {
  if (channel.kind != ChannelKind::model) {
    return channel.expected == channel.running;
  }
  const auto running = probe ? probe->running : RunningVersions{};
  const bool model_loaded = probe && probe->model.has_value();
  return model_loaded == running.model_version.has_value() &&
         (model_loaded || !running.model_artifact_id) &&
         channel.expected == running.model_version &&
         (!channel.expected_artifact_id ||
          channel.expected_artifact_id == running.model_artifact_id);
}

ChannelConsistency locked_expectation(const ChannelConsistency& observation,
                                      const state::StateDocument* locked_state) {
  if (locked_state == nullptr) {
    return observation;
  }
  const auto record = locked_state->channels.find(observation.channel);
  if (record == locked_state->channels.end()) {
    return observation;
  }
  const auto& channel = record->second;
  auto expected = observation;
  expected.kind = channel.kind;
  expected.expected = judged_version(channel.state, channel.current, channel.target);
  expected.expected_artifact_id = channel.state == state::ChannelState::switching
                                      ? channel.target_artifact_id
                                      : channel.current_artifact_id;
  return expected;
}

void check_channels(HealthVerdict& verdict, const CheckInput& input,
                    const state::StateDocument* locked_state) {
  for (const auto& channel : input.channels) {
    if (!channel_is_consistent(locked_expectation(channel, locked_state), input.probe)) {
      verdict.unmet.push_back({.kind = version_consistent, .channel = channel.channel});
    }
  }
  if (!input.combination_compatible) {
    verdict.unmet.push_back({.kind = combination_compatible});
  }
  verdict.unmet.insert(verdict.unmet.end(), input.external_unmet.begin(),
                       input.external_unmet.end());
  std::ranges::sort(verdict.unmet, [](const Condition& left, const Condition& right) {
    return std::tie(left.kind, left.channel) < std::tie(right.kind, right.channel);
  });
}

}  // namespace

std::string to_string(const Condition& condition) {
  if (condition.kind == version_consistent) {
    return std::string{kVersionPrefix} + condition.channel;
  }
  const auto* const entry = std::ranges::find(kConditionNames, condition.kind,
                                              &decltype(kConditionNames)::value_type::first);
  return entry == kConditionNames.end() ? std::string{} : std::string{entry->second};
}

std::optional<Condition> parse_condition(std::string_view text) {
  if (text.starts_with(kVersionPrefix) && text.size() > kVersionPrefix.size()) {
    return Condition{.kind = version_consistent,
                     .channel = std::string{text.substr(kVersionPrefix.size())}};
  }
  const auto* const entry =
      std::ranges::find(kConditionNames, text, &decltype(kConditionNames)::value_type::second);
  return entry == kConditionNames.end() ? std::nullopt
                                        : std::optional{Condition{.kind = entry->first}};
}

HealthSettings health_settings_from(const config::UpdateSettings& settings) {
  return {.check_interval = settings.health_check_interval_s,
          .heartbeat_interval = settings.heartbeat_interval_s,
          .warmup = settings.warmup_s,
          .zero_run = settings.health_zero_run};
}

Expected<Done> validate_check_interval(std::chrono::seconds check_interval,
                                       std::chrono::seconds heartbeat_interval) {
  if (check_interval.count() > 0 && heartbeat_interval.count() > 0 &&
      check_interval % heartbeat_interval == std::chrono::seconds::zero()) {
    return Done{};
  }
  return make_error(Errc::config_invalid, "update.health_check_interval_s (" +
                                              std::to_string(check_interval.count()) +
                                              ") must equal update.heartbeat_interval_s (" +
                                              std::to_string(heartbeat_interval.count()) +
                                              ") or an integer multiple of it");
}

std::optional<Version> judged_version(state::ChannelState state,
                                      const std::optional<Version>& current,
                                      const std::optional<Version>& target) {
  return state == state::ChannelState::switching ? target : current;
}

bool HealthVerdict::has_unmet(ConditionKind kind) const noexcept {
  return std::ranges::any_of(unmet,
                             [kind](const Condition& condition) { return condition.kind == kind; });
}

HealthMonitor::HealthMonitor(const HealthSettings& settings, HealthResultSink& sink,
                             const Clock& clock)
    : settings_{settings}, sink_{&sink}, clock_{&clock} {}

Expected<HealthMonitor> HealthMonitor::create(const HealthSettings& settings,
                                              HealthResultSink& sink, const Clock& clock) {
  if (const auto interval =
          validate_check_interval(settings.check_interval, settings.heartbeat_interval);
      !interval) {
    return Unexpected<Error>{interval.error()};
  }
  if (settings.warmup.count() <= 0 || settings.zero_run == 0) {
    return make_error(Errc::config_invalid,
                      "update.warmup_s and update.health_zero_run must be positive");
  }
  return HealthMonitor{settings, sink, clock};
}

void HealthMonitor::reset_warmup(Progress& progress) {
  progress.phase = CheckPhase::waiting_for_sampling;
}

void HealthMonitor::restart_warmup(WarmupTrigger /*trigger*/) {
  reset_warmup(progress_);
  if (pending_) {
    reset_warmup(pending_->progress);
  }
}

void HealthMonitor::advance_phase(Progress& progress, const std::optional<ProbeData>& probe,
                                  WallTime now) const {
  if (probe) {
    const auto binding = probe->last_binding_switch_at;
    if (binding > progress.last_binding_switch) {
      if (progress.observed_probe) {
        reset_warmup(progress);
      }
      progress.last_binding_switch = binding;
    }
    progress.observed_probe = true;
  }
  const auto steady = clock_->steady_now();
  if (progress.phase == CheckPhase::waiting_for_sampling && probe && probe->clock_synced &&
      valid_active_sampling(*probe)) {
    progress.warmup_start = steady;
    progress.warmup_wall_start = now;
    progress.warmup_length = settings_.warmup;
    if (probe->model) {
      progress.warmup_length = std::max(progress.warmup_length, probe->model->window);
    }
    progress.phase = CheckPhase::warming_up;
  } else if (progress.phase == CheckPhase::warming_up &&
             steady - progress.warmup_start >= progress.warmup_length) {
    progress.phase = CheckPhase::judged;
  }
}

HealthVerdict HealthMonitor::evaluate(Progress& progress, const CheckInput& input,
                                      const std::optional<std::uint64_t>& queue_baseline,
                                      const state::StateDocument* locked_state) const {
  const auto now = clock_->wall_now();
  advance_phase(progress, input.probe, now);
  HealthVerdict verdict{.phase = progress.phase,
                        .unmet = {},
                        .last_observed_queue_write_failures_total = queue_baseline};
  if (progress.phase == CheckPhase::warming_up) {
    if (!progress.restart_baseline) {
      progress.restart_baseline = input.process.restart_count;
    }
    return verdict;
  }

  const auto restarts = input.process.restart_count;
  const auto previous = progress.restart_baseline.value_or(restarts);
  verdict.unexpected_exits = restarts >= previous ? restarts - previous : restarts;
  progress.restart_baseline = restarts;
  if (!input.process.running || verdict.unexpected_exits > 0) {
    verdict.unmet.push_back({.kind = process_running});
  }
  if (progress.phase == CheckPhase::judged) {
    if (input.probe) {
      check_probe(verdict, *input.probe, now, progress.warmup_wall_start, settings_);
    } else {
      verdict.unmet.push_back({.kind = pipeline_activity});
    }
    check_channels(verdict, input, locked_state);
  }
  verdict.healthy = verdict.unmet.empty();
  verdict.failures = verdict.healthy ? 0 : std::max(std::uint32_t{1}, verdict.unexpected_exits);
  return verdict;
}

HealthVerdict HealthMonitor::check(const CheckInput& input) {
  return evaluate(progress_, input, input.last_observed_queue_write_failures_total);
}

Expected<HealthVerdict> HealthMonitor::retry_commit(state::StateStore& store,
                                                    PendingCheck& pending) {
  if (pending.store != &store) {
    return make_error(Errc::invalid_argument, "retry health check with the original state store");
  }

  const auto committed = store.update({}, pending.candidate);
  if (!committed) {
    if (!pending.candidate) {
      pending_.reset();
    }
    return Unexpected<Error>{committed.error()};
  }
  progress_ = pending.progress;
  auto verdict = std::move(pending.verdict);
  pending_.reset();
  return verdict;
}

Expected<HealthVerdict> HealthMonitor::check_and_store(const CheckInput& input,
                                                       state::StateStore& store) {
  if (pending_) {
    return retry_commit(store, *pending_);
  }
  PendingCheck attempt{.store = &store, .progress = progress_, .verdict = {}, .candidate = {}};
  const auto committed = store.update(
      [&](const state::StateDocument& current) -> Expected<state::StateDocument> {
        attempt.verdict =
            evaluate(attempt.progress, input,
                     current.health.last_observed_queue_write_failures_total, &current);
        auto next = current;
        if (attempt.verdict.phase != CheckPhase::warming_up) {
          next.health.healthy = attempt.verdict.healthy;
          next.health.unmet.clear();
          std::ranges::transform(attempt.verdict.unmet, std::back_inserter(next.health.unmet),
                                 [](const Condition& condition) { return to_string(condition); });
          next.health.last_observed_queue_write_failures_total =
              attempt.verdict.last_observed_queue_write_failures_total;
        }
        return next;
      },
      attempt.candidate);
  if (!committed) {
    if (attempt.candidate) {
      pending_ = std::move(attempt);
    }
    return Unexpected<Error>{committed.error()};
  }
  progress_ = attempt.progress;
  return std::move(attempt.verdict);
}

Expected<Done> HealthMonitor::confirm_trial(const HealthVerdict& verdict,
                                            const std::vector<TrialStatus>& in_trial) {
  if (!verdict.passed() || phase() != CheckPhase::judged) {
    return Done{};
  }
  for (const auto& trial : in_trial) {
    if (trial.kind == ChannelKind::image && !slots_marked_this_boot_.contains(trial.channel)) {
      if (const auto result = sink_->mark_slot_good(trial.channel); !result) {
        return result;
      }
      slots_marked_this_boot_.insert(trial.channel);
    }
  }
  for (const auto& trial : in_trial) {
    if (!trial.applied_recorded) {
      if (const auto result = sink_->record_applied(trial.channel); !result) {
        return result;
      }
    }
  }
  return Done{};
}

CheckPhase HealthMonitor::phase() const noexcept { return progress_.phase; }

}  // namespace phm::runtime::health
