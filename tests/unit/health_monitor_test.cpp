// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <phm/runtime/health/health_monitor.hpp>
#include <phm/runtime/health/probe_file.hpp>
#include <phm/runtime/state/state_store.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "support/fake_clock.hpp"

namespace phm::runtime::health {
namespace {

using namespace std::chrono_literals;
using enum CheckPhase;
using enum ConditionKind;

constexpr HealthSettings kSettings{
    .check_interval = 30s, .heartbeat_interval = 10s, .warmup = 60s, .zero_run = 3};

template <class T>
T& required(std::optional<T>& value) {
  if (!value) {
    throw std::runtime_error{"missing required test value"};
  }
  return *value;
}

class RecordingSink final : public HealthResultSink {
 public:
  Expected<Done> mark_slot_good(const std::string& channel) override {
    calls_.push_back("mark:" + channel);
    if (fail_mark_) {
      return make_error(Errc::io_failed, "mark failed");
    }
    return Done{};
  }

  Expected<Done> record_applied(const std::string& channel) override {
    calls_.push_back("applied:" + channel);
    if (fail_record_) {
      return make_error(Errc::io_failed, "record failed");
    }
    return Done{};
  }

  [[nodiscard]] const std::vector<std::string>& calls() const { return calls_; }
  void clear_calls() { calls_.clear(); }
  void fail_mark(bool fail) { fail_mark_ = fail; }
  void fail_record(bool fail) { fail_record_ = fail; }

 private:
  std::vector<std::string> calls_;
  bool fail_mark_ = false;
  bool fail_record_ = false;
};

class HealthMonitorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto monitor = HealthMonitor::create(kSettings, sink_, clock_);
    ASSERT_TRUE(monitor) << monitor.error().message;
    monitor_.emplace(std::move(monitor).value());
  }

  [[nodiscard]] CheckInput input_from(std::string_view fixture = "healthy.json") {
    ProbeFile source{std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / "probe" / fixture};
    auto parsed = source.read_probe();
    if (!parsed) {
      ADD_FAILURE() << parsed.error().message;
      return {};
    }
    auto probe = std::move(parsed).value();
    const auto fixture_time = probe.written_at.value_or(clock_.wall_now());
    const auto offset = clock_.wall_now() - fixture_time;
    const auto adjust = [offset](std::optional<WallTime>& time) {
      if (time) {
        *time += offset;
      }
    };
    adjust(probe.written_at);
    adjust(probe.last_reading_at);
    adjust(probe.last_feature_at);
    adjust(probe.last_inference_at);
    adjust(probe.last_queue_write_failure_at);
    adjust(probe.last_binding_switch_at);
    if (probe.inference_skip) {
      probe.inference_skip->at += offset;
    }
    return {.probe = std::move(probe),
            .process = {.running = true},
            .channels = {},
            .external_unmet = {},
            .last_observed_queue_write_failures_total = std::nullopt};
  }

  void finish_warmup() {
    ASSERT_EQ(monitor().check(input_from()).phase, warming_up);
    clock_.advance(60s);
  }

  [[nodiscard]] HealthMonitor& monitor() { return required(monitor_); }
  [[nodiscard]] test::FakeClock& clock() { return clock_; }
  [[nodiscard]] RecordingSink& sink() { return sink_; }

 private:
  test::FakeClock clock_{WallTime{1767226200000ms}};
  RecordingSink sink_;
  std::optional<HealthMonitor> monitor_;
};

void expect_only(const HealthVerdict& verdict, ConditionKind kind, std::string channel = {}) {
  EXPECT_EQ(verdict.phase, judged);
  EXPECT_FALSE(verdict.healthy);
  EXPECT_EQ(verdict.unmet, (std::vector{Condition{.kind = kind, .channel = std::move(channel)}}));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(HealthIntervalTest, RequiresPositiveMultipleOfHeartbeat) {
  EXPECT_TRUE(validate_check_interval(10s, 10s));
  EXPECT_TRUE(validate_check_interval(30s, 10s));
  for (const auto& [check, heartbeat] :
       std::array{std::pair{45s, 30s}, std::pair{5s, 10s}, std::pair{0s, 10s}, std::pair{30s, 0s},
                  std::pair{-10s, 10s}}) {
    const auto result = validate_check_interval(check, heartbeat);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::config_invalid);
    EXPECT_NE(result.error().message.find("update.health_check_interval_s"), std::string::npos);
    EXPECT_NE(result.error().message.find("update.heartbeat_interval_s"), std::string::npos);
  }
}

TEST(HealthIntervalTest, CopiesSettingsAndRejectsInvalidConstruction) {
  config::UpdateSettings config;
  config.health_check_interval_s = kSettings.check_interval;
  config.heartbeat_interval_s = kSettings.heartbeat_interval;
  config.warmup_s = kSettings.warmup;
  config.health_zero_run = kSettings.zero_run;
  const auto settings = health_settings_from(config);
  EXPECT_EQ(settings.check_interval, kSettings.check_interval);
  EXPECT_EQ(settings.heartbeat_interval, kSettings.heartbeat_interval);
  EXPECT_EQ(settings.warmup, kSettings.warmup);
  EXPECT_EQ(settings.zero_run, kSettings.zero_run);

  RecordingSink sink;
  const test::FakeClock clock;
  EXPECT_TRUE(HealthMonitor::create(settings, sink, clock));
  auto invalid = settings;
  invalid.check_interval = 45s;
  invalid.heartbeat_interval = 30s;
  EXPECT_FALSE(HealthMonitor::create(invalid, sink, clock));
  invalid = settings;
  invalid.warmup = 0s;
  EXPECT_FALSE(HealthMonitor::create(invalid, sink, clock));
  invalid = settings;
  invalid.zero_run = 0;
  EXPECT_FALSE(HealthMonitor::create(invalid, sink, clock));
}

TEST_F(HealthMonitorTest, JudgesOnlyProcessBeforeSamplingBegins) {
  auto input = input_from("clock_not_synced.json");
  input.external_unmet = {{.kind = model_load}};
  input.combination_compatible = false;
  required(input.probe).queue_write_failures_total.reset();
  EXPECT_EQ(monitor().phase(), waiting_for_sampling);
  const auto running = monitor().check(input);
  EXPECT_EQ(running.phase, waiting_for_sampling);
  EXPECT_TRUE(running.healthy);
  EXPECT_FALSE(running.passed());
  EXPECT_FALSE(running.last_observed_queue_write_failures_total);

  input.process.running = false;
  const auto stopped = monitor().check(input);
  EXPECT_EQ(stopped.phase, waiting_for_sampling);
  EXPECT_EQ(stopped.unmet, (std::vector{Condition{.kind = process_running}}));
  EXPECT_EQ(stopped.failures, 1U);

  required(input.probe).clock_synced = true;
  required(input.probe).sampling_started = false;
  EXPECT_EQ(monitor().check(input).phase, waiting_for_sampling);
  required(input.probe).sampling_started.reset();
  required(input.probe).sampling_stopped = true;
  EXPECT_EQ(monitor().check(input).phase, waiting_for_sampling);
  required(input.probe).sampling_stopped.reset();
  EXPECT_EQ(monitor().check(input).phase, warming_up);
}

TEST_F(HealthMonitorTest, WarmupJudgesNothingUntilConfiguredDurationElapses) {
  auto input = input_from("queue_write_failed.json");
  input.process.running = false;
  EXPECT_EQ(monitor().check(input).phase, warming_up);
  clock().advance(59s);
  const auto warm = monitor().check(input);
  EXPECT_EQ(warm.phase, warming_up);
  EXPECT_TRUE(warm.unmet.empty());
  EXPECT_EQ(warm.failures, 0U);
  EXPECT_FALSE(warm.last_observed_queue_write_failures_total);
  clock().advance(1s);
  EXPECT_TRUE(monitor().check(input_from()).passed());
}

TEST_F(HealthMonitorTest, LongerFractionalModelWindowExtendsWarmup) {
  auto input = input_from("long_window.json");
  ASSERT_TRUE(input.probe && required(input.probe).model);
  required(required(input.probe).model).window = std::chrono::duration<double>{120.5};
  EXPECT_EQ(monitor().check(input).phase, warming_up);
  clock().advance(120s);
  EXPECT_EQ(monitor().check(input).phase, warming_up);
  clock().advance(499ms);
  EXPECT_EQ(monitor().check(input).phase, warming_up);
  clock().advance(1ms);
  input = input_from();
  EXPECT_TRUE(monitor().check(input).passed());
}

TEST_F(HealthMonitorTest, EveryExplicitTriggerRestartsWarmup) {
  constexpr std::array triggers{WarmupTrigger::boot, WarmupTrigger::application_restart,
                                WarmupTrigger::model_reload, WarmupTrigger::switch_version,
                                WarmupTrigger::input_mapping_change};
  finish_warmup();
  for (const auto trigger : triggers) {
    EXPECT_TRUE(monitor().check(input_from()).passed());
    monitor().restart_warmup(trigger);
    EXPECT_EQ(monitor().phase(), waiting_for_sampling);
    EXPECT_EQ(monitor().check(input_from()).phase, warming_up);
    clock().advance(60s);
  }
}

TEST_F(HealthMonitorTest, BindingSwitchRestartsWarmupOnlyOnce) {
  finish_warmup();
  ASSERT_TRUE(monitor().check(input_from()).passed());
  auto switched_input = input_from("binding_switched.json");
  const auto switched = required(required(switched_input.probe).last_binding_switch_at);
  auto input = input_from();
  required(input.probe).last_binding_switch_at = switched;
  EXPECT_EQ(monitor().check(input).phase, warming_up);
  clock().advance(59s);
  EXPECT_EQ(monitor().check(input).phase, warming_up);
  clock().advance(1s);
  input = input_from();
  required(input.probe).last_binding_switch_at = switched;
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).last_binding_switch_at = switched - 1s;
  EXPECT_TRUE(monitor().check(input).passed());
}

TEST_F(HealthMonitorTest, CountsUnexpectedExitsDuringWarmupAndAfterCounterReset) {
  auto before = input_from("clock_not_synced.json");
  before.process.restart_count = 7;
  EXPECT_EQ(monitor().check(before).unexpected_exits, 0U);
  finish_warmup();

  auto input = input_from();
  input.process.restart_count = 9;
  const auto exits = monitor().check(input);
  expect_only(exits, process_running);
  EXPECT_EQ(exits.unexpected_exits, 2U);
  EXPECT_EQ(exits.failures, 2U);
  EXPECT_TRUE(monitor().check(input).passed());
  input.process.restart_count = 1;
  const auto reset = monitor().check(input);
  expect_only(reset, process_running);
  EXPECT_EQ(reset.unexpected_exits, 1U);
  EXPECT_EQ(reset.failures, 1U);
  input.process.running = false;
  expect_only(monitor().check(input), process_running);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(HealthMonitorTest, FirstObservationSeedsRestartBaselineDuringWarmup) {
  auto input = input_from();
  input.process.restart_count = 7;
  const auto first = monitor().check(input);
  EXPECT_EQ(first.phase, warming_up);
  EXPECT_EQ(first.unexpected_exits, 0U);
  input.process.restart_count = 8;
  EXPECT_EQ(monitor().check(input).phase, warming_up);
  clock().advance(60s);
  input = input_from();
  input.process.restart_count = 9;
  const auto first_judged = monitor().check(input);
  expect_only(first_judged, process_running);
  EXPECT_EQ(first_judged.unexpected_exits, 2U);
  EXPECT_EQ(first_judged.failures, 2U);
}

TEST_F(HealthMonitorTest, ReadsFeaturesAndUsesFractionalInferenceStride) {
  finish_warmup();
  expect_only(monitor().check(input_from("stale_pipeline.json")), pipeline_activity);
  auto input = input_from();
  const auto now = clock().wall_now();
  required(input.probe).last_reading_at = now - 30s;
  required(input.probe).last_feature_at = now - 30s;
  required(input.probe).last_inference_at = now - 30s;
  EXPECT_TRUE(monitor().check(input).passed());
  required(required(input.probe).model).stride = std::chrono::duration<double>{40.5};
  required(input.probe).last_inference_at = now - 40500ms;
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).last_inference_at = now - 40501ms;
  expect_only(monitor().check(input), pipeline_activity);
}

TEST_F(HealthMonitorTest, NoModelNeedsOnlyReadingsAndMissingProbeFailsPipeline) {
  finish_warmup();
  auto input = input_from("no_model.json");
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).last_reading_at.reset();
  expect_only(monitor().check(input), pipeline_activity);
  input.probe.reset();
  expect_only(monitor().check(input), pipeline_activity);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(HealthMonitorTest, ExplicitDeliberateStopWaivesPipelineAndOutputs) {
  finish_warmup();
  auto input = input_from("sampling_stopped.json");
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).last_queue_write_failure_at = clock().wall_now();
  expect_only(monitor().check(input), queue_writes);
  required(input.probe).last_queue_write_failure_at.reset();
  required(input.probe).sampling_stopped.reset();
  const auto unexplained = monitor().check(input);
  EXPECT_EQ(unexplained.unmet, (std::vector{Condition{.kind = pipeline_activity},
                                            Condition{.kind = plausible_outputs}}));
  input = input_from();
  required(input.probe).sampling_stopped = true;
  expect_only(monitor().check(input), pipeline_activity);
  required(input.probe).sampling_stopped.reset();
  required(input.probe).sampling_started = false;
  expect_only(monitor().check(input), pipeline_activity);
}

TEST_F(HealthMonitorTest, QualifyingSkipWaivesFeaturesInferenceAndOutputs) {
  finish_warmup();
  auto input = input_from();
  const auto now = clock().wall_now();
  required(input.probe).last_feature_at.reset();
  required(input.probe).last_inference_at = now - 31s;
  required(input.probe).recent_outputs.clear();
  // Legacy suspension alone establishes no exemption.
  required(input.probe).inference_suspended = true;
  const auto legacy = monitor().check(input);
  EXPECT_TRUE(legacy.has_unmet(pipeline_activity));
  EXPECT_TRUE(legacy.has_unmet(plausible_outputs));

  required(input.probe).inference_skip =
      InferenceSkip{.quality = SensorQuality::timeout, .at = now - 30s};
  auto verdict = monitor().check(input);
  EXPECT_TRUE(verdict.passed());
  EXPECT_EQ(verdict.sensor_skip, required(input.probe).inference_skip);
  required(required(input.probe).inference_skip).at = now;
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).last_reading_at = now - 30001ms;
  expect_only(monitor().check(input), pipeline_activity);
  required(input.probe).last_reading_at = now;
  required(input.probe).last_inference_at = now;
  verdict = monitor().check(input);
  EXPECT_FALSE(verdict.sensor_skip);
  EXPECT_TRUE(verdict.has_unmet(pipeline_activity));
  EXPECT_TRUE(verdict.has_unmet(plausible_outputs));
}

TEST_F(HealthMonitorTest, FutureAndStaleSkipEventsCannotWaivePipeline) {
  finish_warmup();
  auto input = input_from();
  const auto now = clock().wall_now();
  required(input.probe).last_feature_at.reset();
  required(input.probe).last_inference_at.reset();
  for (const auto offset : std::array{-30001ms, 1ms}) {
    required(input.probe).inference_skip =
        InferenceSkip{.quality = SensorQuality::timeout, .at = now + offset};
    const auto verdict = monitor().check(input);
    expect_only(verdict, pipeline_activity);
    EXPECT_FALSE(verdict.sensor_skip);
  }
}

TEST_F(HealthMonitorTest, SkipPredatingCurrentWarmupCannotWaivePipeline) {
  auto settings = kSettings;
  settings.warmup = 5s;
  auto short_warmup = HealthMonitor::create(settings, sink(), clock());
  ASSERT_TRUE(short_warmup);
  auto input = input_from();
  required(required(input.probe).model).window = 2s;
  const auto started = clock().wall_now();
  ASSERT_EQ(short_warmup.value().check(input).phase, warming_up);
  clock().advance(5s);
  required(input.probe).last_feature_at.reset();
  required(input.probe).last_inference_at.reset();
  required(input.probe).inference_skip =
      InferenceSkip{.quality = SensorQuality::timeout, .at = started - 1ms};
  expect_only(short_warmup.value().check(input), pipeline_activity);
  required(required(input.probe).inference_skip).at = started;
  EXPECT_TRUE(short_warmup.value().check(input).passed());
}

TEST_F(HealthMonitorTest, BoundsApplyToScoreAndFinitenessAppliesToEveryValue) {
  finish_warmup();
  expect_only(monitor().check(input_from("nonfinite_output.json")), plausible_outputs);
  auto input = input_from();
  required(required(input.probe).model).output_range = OutputRange{.min = 0.0, .max = 1.0};
  required(input.probe).recent_outputs = {{0.0, 4.0}, {1.0, -3.0}};
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).recent_outputs.front().front() = -0.01;
  expect_only(monitor().check(input), plausible_outputs);
  required(input.probe).recent_outputs.front().front() = 0.0;
  required(input.probe).recent_outputs.back().back() = std::numeric_limits<double>::infinity();
  expect_only(monitor().check(input), plausible_outputs);
  required(required(input.probe).model).output_range = OutputRange{.min = 0.0, .max = std::nullopt};
  required(input.probe).recent_outputs = {{2.0}, {0.0}, {0.0}, {0.0}};
  expect_only(monitor().check(input), plausible_outputs);
  required(input.probe).consecutive_zero_outputs = 3;
  EXPECT_TRUE(monitor().check(input).passed());
  required(required(input.probe).model).output_range.reset();
  expect_only(monitor().check(input), plausible_outputs);
}

TEST_F(HealthMonitorTest, UnboundedRangeRequiresSufficientConsistentTrailingZeroEvidence) {
  finish_warmup();
  auto input = input_from("zero_run.json");
  expect_only(monitor().check(input), plausible_outputs);

  auto settings = kSettings;
  settings.zero_run = 4;
  auto monitor_with_higher_threshold = HealthMonitor::create(settings, sink(), clock());
  ASSERT_TRUE(monitor_with_higher_threshold);
  EXPECT_EQ(monitor_with_higher_threshold.value().check(input_from()).phase, warming_up);
  clock().advance(60s);
  input = input_from("zero_run.json");
  EXPECT_TRUE(monitor_with_higher_threshold.value().check(input).passed());

  required(input.probe).consecutive_zero_outputs.reset();
  required(input.probe).recent_outputs = {{0.0}};
  expect_only(monitor().check(input), plausible_outputs);
  required(input.probe).consecutive_zero_outputs = 2;
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).consecutive_zero_outputs = 0;
  expect_only(monitor().check(input), plausible_outputs);
  required(input.probe).recent_outputs = {{1.0}, {0.0}};
  required(input.probe).consecutive_zero_outputs = 2;
  expect_only(monitor().check(input), plausible_outputs);
  required(input.probe).consecutive_zero_outputs = 1;
  EXPECT_TRUE(monitor().check(input).passed());
}

TEST_F(HealthMonitorTest, QueueWriteFailureUsesCountAndClosedTimeInterval) {
  finish_warmup();
  expect_only(monitor().check(input_from("queue_write_failed.json")), queue_writes);
  auto input = input_from("queue_full.json");
  const auto now = clock().wall_now();
  required(input.probe).queue_write_failures_total = 10;
  const auto seeded = monitor().check(input);
  EXPECT_TRUE(seeded.passed());
  EXPECT_EQ(seeded.last_observed_queue_write_failures_total, 10U);

  input.last_observed_queue_write_failures_total = 10;
  required(input.probe).last_queue_write_failure_at = now - 30s;
  expect_only(monitor().check(input), queue_writes);
  required(input.probe).last_queue_write_failure_at = now;
  expect_only(monitor().check(input), queue_writes);
  required(input.probe).last_queue_write_failure_at = now + 1ms;
  EXPECT_TRUE(monitor().check(input).passed());

  required(input.probe).last_queue_write_failure_at = now - 30001ms;
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).queue_write_failures_total = 11;
  const auto increased = monitor().check(input);
  expect_only(increased, queue_writes);
  EXPECT_EQ(increased.last_observed_queue_write_failures_total, 11U);
}

TEST_F(HealthMonitorTest, InvalidQueueEvidencePreservesDurableObservation) {
  finish_warmup();
  auto input = input_from();
  input.last_observed_queue_write_failures_total = 10;
  const auto verify = [this](const CheckInput& candidate) {
    const auto verdict = monitor().check(candidate);
    expect_only(verdict, queue_writes);
    EXPECT_EQ(verdict.last_observed_queue_write_failures_total, 10U);
  };
  required(input.probe).queue_write_failures_total.reset();
  verify(input);
  required(input.probe).queue_write_failures_total = 9;
  verify(input);
  required(input.probe).queue_write_failures_total = 11;
  required(input.probe).malformed_queue_evidence = true;
  verify(input);
  required(input.probe).malformed_queue_evidence = false;
  required(input.probe).last_queue_write_result = QueueWriteResult::failed;
  required(input.probe).last_queue_write_failure_at.reset();
  verify(input);
}

TEST_F(HealthMonitorTest, NetworkSignalsDoNotAffectHealth) {
  finish_warmup();
  EXPECT_TRUE(monitor().check(input_from("network_down.json")).passed());
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(HealthMonitorTest, ChecksVersionsArtifactIdentityCompatibilityAndExternalConditions) {
  finish_warmup();
  auto input = input_from();
  input.channels = {
      {.channel = "model",
       .expected = required(input.probe).running.model_version,
       .running = required(input.probe).running.model_version,
       .kind = ChannelKind::model,
       .expected_artifact_id = "expected-artifact"},
      {.channel = "app",
       .expected = Version::parse("1.5.0"),
       .running = required(input.probe).running.application_version,
       .kind = ChannelKind::application,
       .expected_artifact_id = std::nullopt},
  };
  required(input.probe).running.model_artifact_id = "different-artifact";
  input.combination_compatible = false;
  input.external_unmet = {{.kind = model_load}};
  const auto verdict = monitor().check(input);
  EXPECT_EQ(verdict.unmet, (std::vector{Condition{.kind = version_consistent, .channel = "app"},
                                        Condition{.kind = version_consistent, .channel = "model"},
                                        Condition{.kind = combination_compatible},
                                        Condition{.kind = model_load}}));
  input.channels.back().expected = required(input.probe).running.application_version;
  input.combination_compatible = true;
  input.external_unmet.clear();
  expect_only(monitor().check(input), version_consistent, "model");
  required(input.probe).running.model_artifact_id.reset();
  expect_only(monitor().check(input), version_consistent, "model");
  required(input.probe).running.model_artifact_id = "expected-artifact";
  EXPECT_TRUE(monitor().check(input).passed());
  required(input.probe).model.reset();
  expect_only(monitor().check(input), version_consistent, "model");

  input = input_from();
  input.channels = {{.channel = "image",
                     .expected = Version::parse("4.0.0"),
                     .running = Version::parse("3.9.0"),
                     .kind = ChannelKind::image}};
  expect_only(monitor().check(input), version_consistent, "image");
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(HealthConditionTest, NamesRoundTripAndSelectJudgedVersion) {
  constexpr std::array kinds{process_running, pipeline_activity,      plausible_outputs,
                             queue_writes,    combination_compatible, model_load};
  for (const auto kind : kinds) {
    const Condition condition{.kind = kind};
    EXPECT_EQ(parse_condition(to_string(condition)), condition);
  }
  const Condition channel{.kind = version_consistent, .channel = "app"};
  EXPECT_EQ(to_string(channel), "version_consistent:app");
  EXPECT_EQ(parse_condition("version_consistent:app"), channel);
  EXPECT_FALSE(parse_condition("version_consistent:"));
  EXPECT_FALSE(parse_condition("network"));

  const auto current = Version::parse("1.2.3");
  const auto target = Version::parse("2.2.3");
  EXPECT_EQ(judged_version(state::ChannelState::downloading, current, target), current);
  EXPECT_EQ(judged_version(state::ChannelState::verifying, current, target), current);
  EXPECT_EQ(judged_version(state::ChannelState::switching, current, target), target);
  EXPECT_EQ(judged_version(state::ChannelState::trial, current, std::nullopt), current);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(HealthMonitorTest, ConfirmsImageBeforeRecordingAppliedAndRetriesFailedSinkCalls) {
  const std::vector<TrialStatus> trials{{.channel = "image", .kind = ChannelKind::image},
                                        {.channel = "model", .kind = ChannelKind::model}};
  EXPECT_TRUE(monitor().confirm_trial(monitor().check(input_from()), trials));
  EXPECT_TRUE(sink().calls().empty());
  clock().advance(60s);
  const auto verdict = monitor().check(input_from());
  ASSERT_TRUE(verdict.passed());

  sink().fail_mark(true);
  const auto mark = monitor().confirm_trial(verdict, trials);
  ASSERT_FALSE(mark);
  EXPECT_EQ(mark.error().message, "mark failed");
  EXPECT_EQ(sink().calls(), (std::vector<std::string>{"mark:image"}));

  sink().fail_mark(false);
  sink().fail_record(true);
  sink().clear_calls();
  EXPECT_FALSE(monitor().confirm_trial(verdict, trials));
  EXPECT_EQ(sink().calls(), (std::vector<std::string>{"mark:image", "applied:image"}));

  sink().fail_record(false);
  sink().clear_calls();
  EXPECT_TRUE(monitor().confirm_trial(verdict, trials));
  EXPECT_EQ(sink().calls(), (std::vector<std::string>{"applied:image", "applied:model"}));
  sink().clear_calls();
  EXPECT_TRUE(monitor().confirm_trial(
      verdict, {{.channel = "image", .kind = ChannelKind::image, .applied_recorded = true}}));
  EXPECT_TRUE(sink().calls().empty());
  monitor().restart_warmup(WarmupTrigger::model_reload);
  EXPECT_TRUE(monitor().confirm_trial(verdict, trials));
  EXPECT_TRUE(sink().calls().empty());
}

enum class CommitFailure : std::uint8_t { none, before_rename, after_rename };

class InterruptibleFileOps final : public state::FileOps {
 public:
  Expected<std::optional<std::string>> read_file(const std::filesystem::path& path) override {
    return posix_->read_file(path);
  }

  Expected<Done> write_file(const std::filesystem::path& path, std::string_view content) override {
    return posix_->write_file(path, content);
  }

  Expected<Done> fsync_file(const std::filesystem::path& path) override {
    return posix_->fsync_file(path);
  }

  Expected<Done> rename_file(const std::filesystem::path& from,
                             const std::filesystem::path& to) override {
    if (failure_ == CommitFailure::before_rename) {
      return make_error(Errc::io_failed, "rename failed");
    }
    return posix_->rename_file(from, to);
  }

  Expected<Done> fsync_directory(const std::filesystem::path& path) override {
    if (failure_ == CommitFailure::after_rename) {
      return make_error(Errc::io_failed, "directory sync failed");
    }
    return posix_->fsync_directory(path);
  }

  Expected<Done> remove_if_exists(const std::filesystem::path& path) override {
    return posix_->remove_if_exists(path);
  }

  void simulate_failure(CommitFailure failure) { failure_ = failure; }

 private:
  CommitFailure failure_ = CommitFailure::none;
  std::unique_ptr<state::FileOps> posix_{state::make_posix_file_ops()};
};

class HealthStoreTest : public HealthMonitorTest {
 protected:
  // GoogleTest assertion macros inflate the measured complexity.
  // NOLINTNEXTLINE(readability-function-cognitive-complexity)
  void SetUp() override {
    HealthMonitorTest::SetUp();
    ASSERT_FALSE(HasFatalFailure());
    auto pattern = (std::filesystem::temp_directory_path() / "runtime-health-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    options_.state_file = directory_ / "state.json";
    options_.shipped_versions_file = directory_ / "shipped.json";
    {
      std::ofstream shipped{options_.shipped_versions_file};
      shipped << R"({"format_version":1,"channels":{}})";
      shipped.close();
      ASSERT_TRUE(shipped);
    }
    auto files = std::make_unique<InterruptibleFileOps>();
    files_ = files.get();
    auto store = state::StateStore::open(options_, clock(), std::move(files));
    ASSERT_TRUE(store) << store.error().message;
    store_ = std::move(store).value();
    ASSERT_EQ(monitor().check_and_store(input_from(), *store_).value().phase, warming_up);
    EXPECT_FALSE(store_->document().health.last_observed_queue_write_failures_total);
    clock().advance(60s);
    auto input = input_from();
    required(input.probe).queue_write_failures_total = 10;
    ASSERT_TRUE(monitor().check_and_store(input, *store_).value().passed());
    EXPECT_EQ(store_->document().health.last_observed_queue_write_failures_total, 10U);
  }

  void TearDown() override {
    store_.reset();
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }

  [[nodiscard]] CheckInput later_queue_failure() {
    auto input = input_from();
    required(input.probe).queue_write_failures_total = 11;
    required(input.probe).last_queue_write_failure_at = clock().wall_now() - 2min;
    return input;
  }

  [[nodiscard]] state::StateStore& store() { return *store_; }
  [[nodiscard]] const state::StateStoreOptions& options() { return options_; }
  [[nodiscard]] InterruptibleFileOps& files() { return *files_; }

 private:
  std::filesystem::path directory_;
  state::StateStoreOptions options_;
  std::unique_ptr<state::StateStore> store_;
  InterruptibleFileOps* files_ = nullptr;
};

TEST_F(HealthStoreTest, ReadsLockedBaselineAndPersistsConditionAcrossSupervisorRestart) {
  const auto reopened = state::StateStore::open(options(), clock());
  ASSERT_TRUE(reopened);
  auto fresh_monitor = HealthMonitor::create(kSettings, sink(), clock());
  ASSERT_TRUE(fresh_monitor);
  const auto warmup = fresh_monitor.value().check_and_store(input_from(), *reopened.value());
  ASSERT_TRUE(warmup);
  EXPECT_EQ(warmup.value().phase, warming_up);
  clock().advance(60s);
  auto input = later_queue_failure();
  input.last_observed_queue_write_failures_total = 11;
  const auto verdict = fresh_monitor.value().check_and_store(input, *reopened.value());
  ASSERT_TRUE(verdict);
  expect_only(verdict.value(), queue_writes);
  const auto& health = reopened.value()->document().health;
  EXPECT_EQ(health.last_observed_queue_write_failures_total, 11U);
  EXPECT_EQ(health.healthy, false);
  EXPECT_EQ(health.unmet, (std::vector<std::string>{"queue_writes"}));
  const auto again = fresh_monitor.value().check_and_store(input, *reopened.value());
  ASSERT_TRUE(again);
  EXPECT_TRUE(again.value().passed());
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(HealthStoreTest, RetryAfterRenameFailureUsesFreshLockedBaseline) {
  const auto input = later_queue_failure();
  files().simulate_failure(CommitFailure::before_rename);
  const auto failed = monitor().check_and_store(input, store());
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code, Errc::io_failed);
  EXPECT_EQ(store().document().health.last_observed_queue_write_failures_total, 10U);

  const auto other_writer = state::StateStore::open(options(), clock());
  ASSERT_TRUE(other_writer);
  EXPECT_EQ(other_writer.value()->document().health.last_observed_queue_write_failures_total, 10U);
  const auto changed = other_writer.value()->update([](const state::StateDocument& current) {
    auto next = current;
    next.health.last_observed_queue_write_failures_total = 11;
    next.health.recovery_attempts = 2;
    return next;
  });
  ASSERT_TRUE(changed);
  files().simulate_failure(CommitFailure::none);
  const auto retried = monitor().check_and_store(input, store());
  ASSERT_TRUE(retried);
  EXPECT_TRUE(retried.value().passed());
  EXPECT_EQ(store().document().health.recovery_attempts, 2U);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(HealthStoreTest, RetryAfterDirectorySyncFailureReturnsOriginalVerdict) {
  const auto input = later_queue_failure();
  files().simulate_failure(CommitFailure::after_rename);
  const auto failed = monitor().check_and_store(input, store());
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code, Errc::io_failed);
  EXPECT_TRUE(sink().calls().empty());

  const auto still_failed = monitor().check_and_store(input, store());
  ASSERT_FALSE(still_failed);
  EXPECT_EQ(still_failed.error().code, Errc::io_failed);
  files().simulate_failure(CommitFailure::none);
  const auto retried = monitor().check_and_store(input, store());
  ASSERT_TRUE(retried);
  expect_only(retried.value(), queue_writes);
  EXPECT_EQ(store().document().health.last_observed_queue_write_failures_total, 11U);
  EXPECT_EQ(store().document().health.unmet, (std::vector<std::string>{"queue_writes"}));
  const auto next = monitor().check_and_store(input, store());
  ASSERT_TRUE(next);
  EXPECT_TRUE(next.value().passed());
}

}  // namespace
}  // namespace phm::runtime::health
