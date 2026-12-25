// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/model_load_watch.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "phm/runtime/state/blocklist.hpp"
#include "phm/runtime/state/result_log.hpp"
#include "support/switch_coordinator_fixture.hpp"

namespace phm::runtime::channel {
namespace {

health::ProbeData probe(const std::string& name) {
  auto parsed = health::parse_probe_data(
      read(fs::path{PHM_RUNTIME_FIXTURE_DIR} / "probe" / ("model_load_" + name + ".json")));
  if (!parsed) {
    throw std::runtime_error{parsed.error().message};
  }
  return std::move(parsed).value();
}

// As an application writes it that does not know artifact IDs.
health::ProbeData without_artifact(health::ProbeData data) {
  if (data.model_load) {
    data.model_load->artifact_id.reset();
  }
  return data;
}

class ModelLoadWatchTest : public SwitchCoordinatorTest {
 protected:
  // Model 2.2.0 is in trial, 2.1.0 was replaced during its trial, 2.0.0 is safe.
  void prepare_models() {
    install(app("1.4.0"), "app-1.4.0");
    make_current(*app_, app("1.4.0"), "art-0034", app("1.4.0"), "art-0034");
    install(model("2.0.0"), "model-2.1.0");
    install(model("2.1.0"), "model-2.1.0");
    install(model("2.2.0"), "model-2.1.0");
    make_current(*model_, model("2.2.0"), "art-0043", model("2.0.0"), "art-0040");
  }

  [[nodiscard]] Expected<ModelLoadDecision> evaluate(const health::ProbeData& data) const {
    return ModelLoadWatch{*model_, *store_, *coordinator_}.evaluate(data);
  }

  void expect_no_change(const health::ProbeData& data, ModelLoadOutcome outcome) const {
    const auto before = store_->document();
    const auto decision = evaluate(data);
    ASSERT_TRUE(decision) << decision.error().message;
    EXPECT_EQ(decision.value().outcome, outcome);
    EXPECT_FALSE(decision.value().rollback);
    EXPECT_EQ(store_->document(), before);
    EXPECT_TRUE(steps_->take().empty());
  }
};

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ModelLoadWatchTest, RollsBackOnTheFirstReport) {
  for (const auto* const name : {"unsupported", "unknown_values"}) {
    SCOPED_TRACE(name);
    TearDown();
    SetUp();
    prepare_models();
    ASSERT_EQ(record("model").failure_count, 0U);

    const auto decision = evaluate(probe(name));

    ASSERT_TRUE(decision) << decision.error().message;
    EXPECT_EQ(decision.value().outcome, ModelLoadOutcome::rolled_back);
    const auto& rollback = decision.value().rollback;
    EXPECT_TRUE(rollback && rollback->application_running);
    EXPECT_EQ(running(*model_), model("2.0.0")) << "the safe model, not the previous one";
    EXPECT_EQ(steps_->take(), (Strings{"rename", "sync", "signal app.service SIGHUP"}));
    EXPECT_EQ(results(), (Strings{"model art-0043 2.2.0 rolled_back_load"}));
    EXPECT_TRUE(state::Blocklist::contains(store_->document(), "model", "art-0043",
                                           model("2.2.0").version));
    EXPECT_EQ(retained(*model_), (std::vector{model("2.1.0"), model("2.0.0")}));
    EXPECT_EQ(record("model").state, ChannelState::confirmed);

    // The application has not tried the safe model yet.
    expect_no_change(probe(name), ModelLoadOutcome::other_model);
  }
}

TEST_F(ModelLoadWatchTest, OtherReportsChangeNothing) {
  prepare_models();
  expect_no_change({}, ModelLoadOutcome::no_report);
  expect_no_change(probe("unknown_result"), ModelLoadOutcome::no_report);
  expect_no_change(probe("ok"), ModelLoadOutcome::loaded);
  expect_no_change(probe("other_version"), ModelLoadOutcome::other_model);
}

TEST_F(ModelLoadWatchTest, AReportAboutAnotherArtifactWithTheSameVersionIsIgnored) {
  prepare_models();
  change(
      [](StateDocument& document) { document.channels["model"].current_artifact_id = "art-0044"; });
  expect_no_change(probe("unsupported"), ModelLoadOutcome::other_model);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ModelLoadWatchTest, AReportWithoutAnArtifactCountsOnlyForAUniqueVersion) {
  const auto report = without_artifact(probe("unsupported"));
  prepare_models();
  install(package("other-model", "2.2.0"), "model-2.1.0");
  expect_no_change(report, ModelLoadOutcome::ambiguous);
  EXPECT_TRUE(is_load_failure(ModelLoadOutcome::ambiguous));

  ASSERT_TRUE(model_->remove(package("other-model", "2.2.0")));
  change([](StateDocument& document) {
    document.blocklist = {{.channel = "model",
                           .artifact_id = "art-0042",
                           .version = model("2.2.0").version,
                           .code = "rolled_back_load",
                           .at = {}}};
  });
  expect_no_change(report, ModelLoadOutcome::ambiguous);

  change([](StateDocument& document) { document.blocklist.clear(); });
  const auto decision = evaluate(report);
  ASSERT_TRUE(decision) << decision.error().message;
  EXPECT_EQ(decision.value().outcome, ModelLoadOutcome::rolled_back);
}

TEST_F(ModelLoadWatchTest, ASafeModelIsNotRolledBack) {
  prepare_models();
  make_current(*model_, model("2.2.0"), "art-0043", model("2.2.0"), "art-0043");
  expect_no_change(probe("unsupported"), ModelLoadOutcome::current_not_loadable);
  EXPECT_TRUE(is_load_failure(ModelLoadOutcome::current_not_loadable));
}

TEST_F(ModelLoadWatchTest, AFirstModelWithoutASafeOneStaysCurrent) {
  prepare_models();
  change([](StateDocument& document) {
    auto& record = document.channels["model"];
    record.safe.reset();
    record.safe_name.reset();
    record.safe_artifact_id.reset();
  });
  expect_no_change(probe("unsupported"), ModelLoadOutcome::current_not_loadable);
}

// Model 2.1.0 stays installed, but it was never confirmed.
TEST_F(ModelLoadWatchTest, AMissingSafeModelLeavesTheCurrentOne) {
  prepare_models();
  ASSERT_TRUE(model_->remove(model("2.0.0")));
  expect_no_change(probe("unsupported"), ModelLoadOutcome::current_not_loadable);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ModelLoadWatchTest, ADamagedSafeModelLeavesTheCurrentOne) {
  for (const bool is_resumed : {false, true}) {
    SCOPED_TRACE(is_resumed);
    TearDown();
    SetUp();
    prepare_models();
    if (is_resumed) {
      steps_->fail_at("rename");
      ASSERT_FALSE(evaluate(probe("unsupported")));
      restart_updater();
    }
    sign(*model_, model("2.0.0"), "changed");

    if (is_resumed) {
      const auto report = coordinator_->ensure_compatible();
      ASSERT_TRUE(report) << report.error().message;
      EXPECT_TRUE(report.value().application_running);
    }
    const auto decision = evaluate(probe("unsupported"));

    ASSERT_TRUE(decision) << decision.error().message;
    EXPECT_EQ(decision.value().outcome, ModelLoadOutcome::current_not_loadable);
    EXPECT_EQ(running(*model_), model("2.2.0"));
    EXPECT_EQ(results(), (Strings{"model art-0040 2.0.0 rejected_manifest local_copy"}));
    EXPECT_TRUE(steps_->take().empty()) << "the application keeps running";
  }
}

TEST_F(ModelLoadWatchTest, AModelThatFailedAlreadyIsNotRolledBackAgain) {
  prepare_models();
  change([](StateDocument& document) {
    document.channels["model"].start_refused = ResultCode::rolled_back_health;
  });
  expect_no_change(probe("unsupported"), ModelLoadOutcome::current_not_loadable);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ModelLoadWatchTest, AnInterruptedRollbackIsFinishedWithOneResult) {
  for (const auto* const step : {"rename", "sync", "signal app.service SIGHUP"}) {
    SCOPED_TRACE(step);
    TearDown();
    SetUp();
    prepare_models();
    steps_->fail_at(step);
    ASSERT_FALSE(evaluate(probe("unsupported")));

    restart_updater();
    ASSERT_TRUE(coordinator_->ensure_compatible());

    EXPECT_EQ(running(*model_), model("2.0.0"));
    EXPECT_EQ(results(), (Strings{"model art-0043 2.2.0 rolled_back_load"}));
    EXPECT_EQ(steps_->take().back(), "restart app.service");
    expect_no_change(probe("unsupported"), ModelLoadOutcome::other_model);
  }
}

TEST_F(ModelLoadWatchTest, AnApplicationThatWaitsForARestartGetsNoSignalInstead) {
  prepare_models();
  change([](StateDocument& document) { document.channels["app"].restart_pending = true; });
  ASSERT_TRUE(evaluate(probe("unsupported")));
  EXPECT_EQ(steps_->take().back(), "restart app.service");
}

TEST_F(ModelLoadWatchTest, ALaterRejectionKeepsTheRecordedResult) {
  prepare_models();
  ASSERT_TRUE(evaluate(probe("unsupported")));
  const auto written = store_->update([&](const StateDocument& current) {
    return state::ResultLog::append(current,
                                    {.channel = "model",
                                     .artifact_id = "art-0043",
                                     .version = model("2.2.0").version,
                                     .code = ResultCode::rejected_blacklisted},
                                    clock_.wall_now());
  });
  ASSERT_TRUE(written) << written.error().message;
  EXPECT_EQ(results(), (Strings{"model art-0043 2.2.0 rolled_back_load",
                                "model art-0043 2.2.0 rejected_blacklisted"}));
}

}  // namespace
}  // namespace phm::runtime::channel
