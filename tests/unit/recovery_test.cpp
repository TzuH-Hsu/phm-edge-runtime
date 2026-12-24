// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <phm/runtime/health/recovery.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace phm::runtime::health {
namespace {

using namespace std::chrono_literals;
using enum CheckPhase;
using enum ConditionKind;
using Kind = RecoveryAction::Kind;

// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp)
const WallTime kFirst{std::chrono::sys_days{std::chrono::year{2026} / 1 / 1}};
const WallTime kSecond = kFirst + 1h;
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp)

RecoveryPolicy policy(std::uint32_t rollback_after_failures = 3) {
  auto created = RecoveryPolicy::create(rollback_after_failures);
  if (!created) {
    throw std::runtime_error{created.error().message};
  }
  return std::move(created).value();
}

HealthVerdict verdict(CheckPhase phase, const std::vector<ConditionKind>& unmet = {},
                      std::uint32_t failures = 0) {
  HealthVerdict result;
  result.phase = phase;
  result.healthy = unmet.empty();
  for (const auto kind : unmet) {
    result.unmet.push_back({.kind = kind});
  }
  result.failures = failures;
  return result;
}

TrialChannel model(std::uint32_t failure_count, WallTime switched_at = kFirst) {
  return {.channel = "model",
          .kind = ChannelKind::model,
          .switched_at = switched_at,
          .failure_count = failure_count};
}

TrialChannel app(std::uint32_t failure_count, WallTime switched_at = kFirst) {
  return {.channel = "app",
          .kind = ChannelKind::application,
          .switched_at = switched_at,
          .failure_count = failure_count};
}

RecoveryAction roll_back(std::string channel) {
  return {.kind = Kind::roll_back, .channel = std::move(channel)};
}

TEST(RecoveryPolicy, RefusesAThresholdOfZero) {
  const auto created = RecoveryPolicy::create(0);
  ASSERT_FALSE(created);
  EXPECT_EQ(created.error().code, Errc::config_invalid);
  EXPECT_EQ(policy(3).rollback_after_failures(), 3U);
}

TEST(RecoveryPolicy, ReloadsTheModelOnlyForImplausibleOutputs) {
  const RecoveryState state{.in_trial = {model(0)}};
  const RecoveryState counted{.in_trial = {model(1)}, .recovery_attempts = 1};
  const std::vector<std::pair<std::vector<ConditionKind>, Kind>> cases{
      {{plausible_outputs}, Kind::reload_model},
      {{pipeline_activity, plausible_outputs}, Kind::reload_model},
      {{pipeline_activity}, Kind::restart_application},
      {{process_running}, Kind::restart_application},
      {{queue_writes}, Kind::restart_application},
  };
  for (const auto& [unmet, action] : cases) {
    SCOPED_TRACE(to_string({.kind = unmet.front()}));
    EXPECT_EQ(
        policy().decide(verdict(judged, unmet, 1), state),
        (RecoveryDecision{.action = {.kind = action}, .next = counted, .restart_warmup = true}));
  }
}

TEST(RecoveryPolicy, RollsBackWhenTheCountIsReached) {
  RecoveryState state{.in_trial = {model(0)}};
  for (const auto attempt : {1U, 2U}) {
    const auto decision = policy().decide(verdict(judged, {queue_writes}, 1), state);
    EXPECT_EQ(decision.action, (RecoveryAction{.kind = Kind::restart_application})) << attempt;
    state = decision.next;
  }
  EXPECT_EQ(
      policy().decide(verdict(judged, {queue_writes}, 1), state),
      (RecoveryDecision{
          .action = roll_back("model"), .next = {.recovery_attempts = 3}, .restart_warmup = true}));
}

TEST(RecoveryPolicy, OneHealthyCheckResetsTheCounts) {
  const RecoveryState state{.in_trial = {app(1), model(2, kSecond)}, .recovery_attempts = 2};
  EXPECT_EQ(policy().decide(verdict(judged), state),
            (RecoveryDecision{.next = {.in_trial = {app(0), model(0, kSecond)}}}));
}

TEST(RecoveryPolicy, EveryUnexpectedExitCountsAsOneFailure) {
  const RecoveryState state{.in_trial = {model(1)}, .recovery_attempts = 1};
  EXPECT_EQ(policy().decide(verdict(judged, {process_running}, 2), state).action,
            roll_back("model"));
}

TEST(RecoveryPolicy, ACheckWithoutAJudgementChangesNothing) {
  const RecoveryState state{.in_trial = {model(2)}, .recovery_attempts = 2};
  for (const auto phase : {warming_up, waiting_for_sampling}) {
    EXPECT_EQ(policy().decide(verdict(phase), state), (RecoveryDecision{.next = state}));
  }
}

TEST(RecoveryPolicy, AnApplicationThatDoesNotRunIsRestartedBeforeSamplingStarts) {
  EXPECT_EQ(policy().decide(verdict(waiting_for_sampling, {process_running}, 1), {}),
            (RecoveryDecision{.action = {.kind = Kind::restart_application},
                              .next = {.recovery_attempts = 1},
                              .restart_warmup = true}));
}

TEST(RecoveryPolicy, NothingIsRolledBackWhenEveryChannelIsSafe) {
  RecoveryState state{.recovery_attempts = 7};
  for (const auto attempts : {8U, 9U, 10U, 11U}) {
    const auto decision = policy().decide(verdict(judged, {pipeline_activity}, 1), state);
    EXPECT_EQ(decision.action, (RecoveryAction{.kind = Kind::restart_application}));
    EXPECT_EQ(decision.next.recovery_attempts, attempts);
    state = decision.next;
  }
}

TEST(RecoveryPolicy, TheMostRecentlySwitchedChannelIsRolledBackFirst) {
  // The order in the list does not matter, only the time.
  for (const bool is_model_first : {false, true}) {
    SCOPED_TRACE(is_model_first);
    RecoveryState state{.in_trial = {app(2), model(2, kSecond)}, .recovery_attempts = 2};
    if (is_model_first) {
      std::swap(state.in_trial.front(), state.in_trial.back());
    }
    std::vector<RecoveryAction> actions;
    for (int check = 0; check < 4; ++check) {
      const auto decision = policy().decide(verdict(judged, {pipeline_activity}, 1), state);
      actions.push_back(decision.action);
      state = decision.next;
    }
    EXPECT_EQ(actions, (std::vector<RecoveryAction>{roll_back("model"),
                                                    {.kind = Kind::restart_application},
                                                    {.kind = Kind::restart_application},
                                                    roll_back("app")}));
    EXPECT_TRUE(state.in_trial.empty());
    EXPECT_EQ(state.recovery_attempts, 6U);
  }
}

TEST(RecoveryPolicy, TheLaterEntryCountsWhenTwoChannelsSwitchedTogether) {
  EXPECT_EQ(policy().rollback_due({.in_trial = {app(3), model(3)}}), roll_back("model"));
  EXPECT_EQ(policy().rollback_due({.in_trial = {model(3), app(3)}}), roll_back("app"));
}

TEST(RecoveryPolicy, AStoppedIncompatibleApplicationIsLeftAlone) {
  for (const auto& in_trial : {std::vector<TrialChannel>{}, {model(2)}, {model(3)}}) {
    const RecoveryState state{
        .in_trial = in_trial, .recovery_attempts = 2, .application_stopped_incompatible = true};
    for (const auto kind : {process_running, plausible_outputs}) {
      EXPECT_EQ(policy().decide(verdict(judged, {kind}, 1), state),
                (RecoveryDecision{.next = state}));
    }
    EXPECT_EQ(policy().rollback_due(state), RecoveryAction{});
  }
}

TEST(RecoveryPolicy, RollbackIsDueFromTheRecordedCountAlone) {
  EXPECT_EQ(policy().rollback_due({.in_trial = {model(3)}}), roll_back("model"));
  EXPECT_EQ(policy().rollback_due({.in_trial = {model(2)}}), RecoveryAction{});
  EXPECT_EQ(policy().rollback_due({}), RecoveryAction{});
}

TEST(RecoveryPolicy, CountsStopAtTheirMaximum) {
  constexpr auto kMax = std::numeric_limits<std::uint32_t>::max();
  const RecoveryState state{.recovery_attempts = kMax - 1};
  EXPECT_EQ(policy().decide(verdict(judged, {process_running}, 5), state).next.recovery_attempts,
            kMax);
}

}  // namespace
}  // namespace phm::runtime::health
