// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/switch_coordinator.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/state/blocklist.hpp"
#include "support/switch_coordinator_fixture.hpp"

namespace phm::runtime::channel {
namespace {

TEST_F(SwitchCoordinatorTest, AModelSwitchSendsTheReloadSignal) {
  install(app("1.4.0"), "app-1.4.0");
  make_current(*app_, app("1.4.0"), "art-0034", app("1.4.0"), "art-0034");
  stage(model("2.1.0"), "model-2.1.0");
  begin_switch(*model_, model("2.1.0"), "art-0121");

  const auto report = coordinator_->complete_switch("model", model("2.1.0"));

  ASSERT_TRUE(report) << report.error().message;
  EXPECT_TRUE(report.value().application_running);
  EXPECT_EQ(steps_->take(), (Strings{"rename", "sync", "signal app.service SIGHUP"}));
  EXPECT_EQ(running(*model_), model("2.1.0"));
  EXPECT_EQ(record("model").state, ChannelState::trial);
  EXPECT_EQ(record("model").current_artifact_id, "art-0121");
  EXPECT_EQ(record("model").current_name, "example-model");
  EXPECT_FALSE(record("model").target);
  EXPECT_FALSE(record("model").restart_pending);
}

TEST_F(SwitchCoordinatorTest, AnApplicationSwitchRestartsTheApplication) {
  stage(app("1.4.0"), "app-1.4.0");
  begin_switch(*app_, app("1.4.0"), "art-0034");
  ASSERT_TRUE(coordinator_->complete_switch("app", app("1.4.0")));
  EXPECT_EQ(steps_->take(), (Strings{"rename", "sync", "restart app.service"}));
}

TEST_F(SwitchCoordinatorTest, ASwitchThatWasNotRecordedIsRefused) {
  stage(model("2.1.0"), "model-2.1.0");
  const auto report = coordinator_->complete_switch("model", model("2.1.0"));
  ASSERT_FALSE(report);
  EXPECT_EQ(report.error().code, Errc::invalid_argument);
  EXPECT_FALSE(running(*model_));
}

TEST_F(SwitchCoordinatorTest, AFailedReloadIsMadeUpWithARestart) {
  install(app("1.4.0"), "app-1.4.0");
  make_current(*app_, app("1.4.0"), "art-0034", app("1.4.0"), "art-0034");
  stage(model("2.1.0"), "model-2.1.0");
  begin_switch(*model_, model("2.1.0"), "art-0121");
  steps_->fail_at(kReload.front());
  EXPECT_FALSE(coordinator_->complete_switch("model", model("2.1.0")));
  EXPECT_TRUE(record("model").restart_pending);

  restart_updater();
  ASSERT_TRUE(coordinator_->ensure_compatible());
  EXPECT_EQ(steps_->take(), kRestart);
  ASSERT_TRUE(coordinator_->ensure_compatible());
  EXPECT_TRUE(steps_->take().empty()) << "it runs with the current packages already";
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, RollsBackToTheSafePackageAndNotToThePreviousOne) {
  for (const auto* const version : {"1.1.0", "1.2.0", "1.3.0"}) {
    install(app(version), "app-1.3.0");
  }
  make_current(*app_, app("1.3.0"), "art-0033", app("1.1.0"), "art-0031");

  const auto report = coordinator_->roll_back("app", ResultCode::rolled_back_health);

  ASSERT_TRUE(report) << report.error().message;
  EXPECT_EQ(report.value().moves,
            (std::vector{ChannelMove{.channel = "app",
                                     .from = app("1.3.0"),
                                     .to = app("1.1.0"),
                                     .code = ResultCode::rolled_back_health}}));
  EXPECT_FALSE(report.value().cleanup_error);
  EXPECT_EQ(running(*app_), app("1.1.0"));
  EXPECT_EQ(retained(*app_), (std::vector{app("1.2.0"), app("1.1.0")})) << "1.3.0 is deleted";
  EXPECT_TRUE(
      state::Blocklist::contains(store_->document(), "app", "art-0033", app("1.3.0").version));
  EXPECT_EQ(results(), (Strings{"app art-0033 1.3.0 rolled_back_health"}));
  EXPECT_EQ(record("app").state, ChannelState::confirmed);
  EXPECT_EQ(record("app").current_artifact_id, "art-0031");
  EXPECT_EQ(steps_->take(), (Strings{"rename", "sync", "restart app.service"}));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, ADependentChannelReturnsToTheLastSafeCombination) {
  prepare_dependent_rollback(true);

  const auto report = coordinator_->roll_back("app", ResultCode::rolled_back_health);

  ASSERT_TRUE(report) << report.error().message;
  ASSERT_EQ(report.value().moves.size(), 2U);
  EXPECT_EQ(report.value().moves.back(), (ChannelMove{.channel = "model",
                                                      .from = model("2.1.0"),
                                                      .to = model("2.0.0"),
                                                      .code = ResultCode::rolled_back_dependency}));
  ASSERT_EQ(report.value().failures.size(), 1U);
  EXPECT_EQ(report.value().failures.front(),
            (compat::FailedField{.field = compat::Field::runtime_contract,
                                 .channel = "model",
                                 .accepted = "1..2",
                                 .declared = "3"}));
  EXPECT_EQ(running(*app_), app("1.3.0"));
  EXPECT_EQ(running(*model_), model("2.0.0"));
  EXPECT_EQ(results(), (Strings{"app art-0034 1.4.0 rolled_back_health",
                                "model art-0121 2.1.0 rolled_back_dependency"}));
  EXPECT_FALSE(
      state::Blocklist::contains(store_->document(), "model", "art-0121", model("2.1.0").version));
  EXPECT_EQ(retained(*model_).size(), 2U) << "the dependent package did not fail";
  EXPECT_EQ(steps_->take(), (Strings{"rename", "sync", "rename", "sync", "restart app.service"}))
      << "one restart, no signal";
}

TEST_F(SwitchCoordinatorTest, TriesTheOtherRetainedPackagesFromTheHighestVersion) {
  prepare_dependent_rollback(false);
  for (const auto* const version : {"1.8.0", "1.9.0", "1.9.5"}) {
    install(model(version), "model-2.0.0");
  }
  sign(*model_, model("1.9.5"), "changed");
  const auto report = coordinator_->roll_back("app", ResultCode::rolled_back_health);
  ASSERT_TRUE(report) << report.error().message;
  EXPECT_EQ(running(*model_), model("1.9.0"));
  EXPECT_EQ(record("model").state, ChannelState::trial) << "it was never recorded as safe";
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, StopsTheApplicationWhenNoRetainedPackageWorks) {
  prepare_dependent_rollback(false);

  const auto report = coordinator_->roll_back("app", ResultCode::rolled_back_health);

  ASSERT_TRUE(report) << report.error().message;
  EXPECT_FALSE(report.value().application_running);
  EXPECT_EQ(report.value().refused, (Strings{"model"}));
  EXPECT_EQ(steps_->take(), (Strings{"rename", "sync", "stop app.service"}));
  const Strings expected{"app art-0034 1.4.0 rolled_back_health",
                         "model art-0121 2.1.0 rejected_incompatible"};
  EXPECT_EQ(results(), expected);
  EXPECT_FALSE(store_->document().unacknowledged_results.back().detail);
  EXPECT_FALSE(
      state::Blocklist::contains(store_->document(), "model", "art-0121", model("2.1.0").version));

  restart_updater();
  const auto again = coordinator_->ensure_compatible();
  ASSERT_TRUE(again);
  EXPECT_EQ(again.value().refused, (Strings{"model"}));
  EXPECT_EQ(steps_->take(), kStop) << "never started";
  EXPECT_EQ(results(), expected) << "reported once";

  // A model that works brings the application back.
  stage(model("2.2.0"), "model-2.0.0");
  begin_switch(*model_, model("2.2.0"), "art-0122");
  const auto delivered = coordinator_->complete_switch("model", model("2.2.0"));
  ASSERT_TRUE(delivered) << delivered.error().message;
  EXPECT_TRUE(delivered.value().application_running);
  EXPECT_EQ(steps_->take(), (Strings{"rename", "sync", "restart app.service"}))
      << "the restart after the rollback was still due";
  EXPECT_FALSE(record("model").start_refused);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, AnInterruptedRollbackIsFinishedAfterARestart) {
  for (const auto* const step : {"rename", "sync", "restart app.service"}) {
    SCOPED_TRACE(step);
    install(app("1.1.0"), "app-1.3.0");
    install(app("1.3.0"), "app-1.3.0");
    make_current(*app_, app("1.3.0"), "art-0033", app("1.1.0"), "art-0031");
    change([](StateDocument& document) {
      document.unacknowledged_results.clear();
      document.blocklist.clear();
    });
    steps_->fail_at(step);
    const auto stopped = coordinator_->roll_back("app", ResultCode::rolled_back_manual);
    ASSERT_FALSE(stopped);
    EXPECT_EQ(stopped.error().code, Errc::io_failed);
    EXPECT_EQ(running(*app_), std::string_view{step} == "rename" ? app("1.3.0") : app("1.1.0"));
    if (std::string_view{step} != kRestart.front()) {
      EXPECT_TRUE(results().empty()) << "nothing is reported before it is durable";
      EXPECT_EQ(retained(*app_).size(), 2U);
    }

    restart_updater();
    const auto resumed = coordinator_->ensure_compatible();
    ASSERT_TRUE(resumed) << resumed.error().message;
    EXPECT_EQ(running(*app_), app("1.1.0"));
    EXPECT_EQ(results(), (Strings{"app art-0033 1.3.0 rolled_back_manual"}));
    EXPECT_EQ(retained(*app_), (std::vector{app("1.1.0")}));
    EXPECT_EQ(steps_->take().back(), kRestart.front());
  }
}

// The link must not move to a copy that changed after the rollback was recorded.
// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, AResumedRollbackVerifiesItsTargetAgain) {
  prepare_three_applications();
  steps_->fail_at("rename");
  ASSERT_FALSE(coordinator_->roll_back("app", ResultCode::rolled_back_health));
  ASSERT_TRUE(record("app").pending_rollback);
  sign(*app_, app("1.1.0"), "changed");

  restart_updater();
  const auto report = coordinator_->ensure_compatible();

  ASSERT_TRUE(report) << report.error().message;
  EXPECT_EQ(
      report.value().rejections,
      (std::vector{PackageRejection{
          .channel = "app", .package = app("1.1.0"), .code = ResultCode::rejected_manifest}}));
  EXPECT_EQ(running(*app_), app("1.2.0")) << "another verified package";
  EXPECT_EQ(retained(*app_), (std::vector{app("1.2.0")}));
  EXPECT_EQ(results(), (Strings{"app art-0031 1.1.0 rejected_manifest local_copy",
                                "app art-0033 1.3.0 rolled_back_health"}));
  EXPECT_EQ(state::Blocklist::contains(store_->document(), "app", "art-0031", app("1.1.0").version),
            false)
      << "only this copy is damaged";
  EXPECT_FALSE(record("app").safe);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, StopsTheApplicationWhenNoPackageToReturnToIsTrusted) {
  for (const bool is_resumed : {false, true}) {
    SCOPED_TRACE(is_resumed);
    prepare_three_applications();
    ASSERT_TRUE(app_->remove(app("1.2.0")));
    if (is_resumed) {
      steps_->fail_at("rename");
      ASSERT_FALSE(coordinator_->roll_back("app", ResultCode::rolled_back_health));
      restart_updater();
    }
    sign(*app_, app("1.1.0"), "revoked");

    const auto report = is_resumed ? coordinator_->ensure_compatible()
                                   : coordinator_->roll_back("app", ResultCode::rolled_back_health);

    ASSERT_TRUE(report) << report.error().message;
    EXPECT_FALSE(report.value().application_running);
    EXPECT_EQ(report.value().refused, (Strings{"app"}));
    EXPECT_EQ(steps_->take(), kStop);
    EXPECT_EQ(running(*app_), app("1.3.0")) << "the link stays";
    const Strings expected{"app art-0031 1.1.0 rejected_signature",
                           "app art-0033 1.3.0 rolled_back_health"};
    EXPECT_EQ(results(), expected);
    EXPECT_TRUE(
        state::Blocklist::contains(store_->document(), "app", "art-0031", app("1.1.0").version));

    restart_updater();
    ASSERT_TRUE(coordinator_->ensure_compatible());
    EXPECT_EQ(steps_->take(), kStop) << "the failed package never runs again";
    EXPECT_EQ(results(), expected) << "reported once";
  }
}

TEST_F(SwitchCoordinatorTest, APackageThatCannotBeReadNowIsNotRejected) {
  prepare_three_applications();
  steps_->fail_at("rename");
  ASSERT_FALSE(coordinator_->roll_back("app", ResultCode::rolled_back_health));
  restart_updater();
  sign(*app_, app("1.1.0"), "unreadable");
  const auto report = coordinator_->ensure_compatible();
  ASSERT_FALSE(report);
  EXPECT_EQ(report.error().code, Errc::io_failed);
  EXPECT_TRUE(results().empty());
  EXPECT_TRUE(record("app").pending_rollback);
  EXPECT_TRUE(steps_->take().empty()) << "the application does not start either";

  sign(*app_, app("1.1.0"), "signature");
  ASSERT_TRUE(coordinator_->ensure_compatible());
  EXPECT_EQ(running(*app_), app("1.1.0"));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, AResumedSwitchVerifiesTheInstalledCopy) {
  for (const bool is_tampered : {false, true}) {
    SCOPED_TRACE(is_tampered);
    install(model("2.0.0"), "model-2.0.0");
    make_current(*model_, model("2.0.0"), "art-0120", model("2.0.0"), "art-0120");
    stage(model("2.1.0"), "model-2.1.0");
    begin_switch(*model_, model("2.1.0"), "art-0121");
    steps_->fail_at("rename");
    ASSERT_FALSE(coordinator_->complete_switch("model", model("2.1.0")));
    // The staged copy is gone, and the installed one is all there is.
    fs::remove_all(directory_ / "staging/model");
    if (is_tampered) {
      write(model_->package_dir(model("2.1.0")) / "model.bin", "changed");
    }

    restart_updater();
    const auto report = coordinator_->complete_switch("model", model("2.1.0"));

    ASSERT_TRUE(report) << report.error().message;
    EXPECT_EQ(running(*model_), model(is_tampered ? "2.0.0" : "2.1.0"));
    EXPECT_EQ(report.value().rejections.size(), is_tampered ? 1U : 0U);
    EXPECT_EQ(results(), is_tampered
                             ? (Strings{"model art-0121 2.1.0 rejected_manifest local_copy"})
                             : Strings{});
    EXPECT_FALSE(record("model").target);
    EXPECT_EQ(record("model").state, is_tampered ? ChannelState::confirmed : ChannelState::trial);
  }
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, ASwitchWhoseLinkMovedIsFinishedByEnsureCompatible) {
  install(app("1.3.0"), "app-1.3.0");
  make_current(*app_, app("1.3.0"), "art-0033", app("1.3.0"), "art-0033");
  stage(app("1.4.0"), "app-1.4.0");
  begin_switch(*app_, app("1.4.0"), "art-0034");
  steps_->fail_at("sync");
  ASSERT_FALSE(coordinator_->complete_switch("app", app("1.4.0")));
  EXPECT_EQ(running(*app_), app("1.4.0"));
  EXPECT_EQ(record("app").state, ChannelState::switching);

  restart_updater();
  ASSERT_TRUE(coordinator_->ensure_compatible());
  EXPECT_EQ(steps_->take(), kRestart) << "it still ran the old package";
  EXPECT_EQ(record("app").state, ChannelState::trial);
  EXPECT_EQ(record("app").current_artifact_id, "art-0034");
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, ACurrentPackageThatIsNotTrustedIsReplacedBeforeTheStart) {
  prepare_three_applications();
  services_->set(ActiveState::inactive);
  write(app_->package_dir(app("1.3.0")) / "bin/example-app", "changed");
  const auto report = coordinator_->ensure_compatible();
  ASSERT_TRUE(report) << report.error().message;
  EXPECT_EQ(running(*app_), app("1.1.0"));
  EXPECT_EQ(results(), (Strings{"app art-0033 1.3.0 rejected_manifest local_copy"}))
      << "one result for one package";
  EXPECT_EQ(retained(*app_), (std::vector{app("1.2.0"), app("1.1.0")}));
  EXPECT_EQ(steps_->take(), (Strings{"rename", "sync", "restart app.service"}));
}

TEST_F(SwitchCoordinatorTest, AFrozenSafePackageStaysAvailableButAFailedOneDoesNot) {
  for (const auto* const code : {"frozen", "rolled_back_load"}) {
    SCOPED_TRACE(code);
    prepare_three_applications();
    change([&](StateDocument& document) {
      document.blocklist = {{.channel = "app",
                             .artifact_id = "art-0031",
                             .version = app("1.1.0").version,
                             .code = code,
                             .at = {}}};
    });
    ASSERT_TRUE(coordinator_->roll_back("app", ResultCode::rolled_back_health));
    EXPECT_EQ(running(*app_), app(std::string_view{code} == "frozen" ? "1.1.0" : "1.2.0"));
  }
}

TEST_F(SwitchCoordinatorTest, ABlockedArtifactDoesNotHideAnotherOneWithItsVersion) {
  prepare_dependent_rollback(true);
  change([](StateDocument& document) {
    document.blocklist = {{.channel = "model",
                           .artifact_id = "art-0999",
                           .version = model("2.0.0").version,
                           .code = "rejected_hash",
                           .at = {}}};
    document.channels["model"].package_artifact_ids["example-model-2.0.0"] = "art-0120";
  });
  ASSERT_TRUE(coordinator_->roll_back("app", ResultCode::rolled_back_health));
  EXPECT_EQ(running(*model_), model("2.0.0"));
  EXPECT_EQ(record("model").current_artifact_id, "art-0120");
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, AnInterruptedDependentRollbackIsFinished) {
  prepare_dependent_rollback(true);
  ASSERT_TRUE(app_->roll_back_to(app("1.3.0")));
  change([](StateDocument& document) {
    document.channels["app"].pending_rollback =
        state::DirectoryRollback{.name = "example-app",
                                 .version = app("1.3.0").version,
                                 .code = ResultCode::rolled_back_health,
                                 .unknown = {}};
    document.channels["model"].pending_rollback =
        state::DirectoryRollback{.name = "example-model",
                                 .version = model("2.0.0").version,
                                 .code = ResultCode::rolled_back_dependency,
                                 .unknown = {}};
  });
  restart_updater();
  // The model also failed to load. The stronger reason counts.
  ASSERT_TRUE(coordinator_->roll_back("model", ResultCode::rolled_back_load));
  EXPECT_EQ(running(*app_), app("1.3.0"));
  EXPECT_EQ(running(*model_), model("2.0.0"));
  EXPECT_EQ(results(), (Strings{"app art-0034 1.4.0 rolled_back_health",
                                "model art-0121 2.1.0 rolled_back_load"}));
  EXPECT_EQ(retained(*model_), (std::vector{model("2.0.0")}));
}

TEST_F(SwitchCoordinatorTest, RefusesARollbackItCannotDo) {
  install(app("1.3.0"), "app-1.3.0");
  make_current(*app_, app("1.3.0"), "art-0033", app("1.3.0"), "art-0033");
  const auto code = [&](std::string_view channel, ResultCode reason) {
    const auto report = coordinator_->roll_back(channel, reason);
    return report ? std::nullopt : std::optional{report.error().code};
  };
  EXPECT_EQ(code("app", ResultCode::rolled_back_health), Errc::not_found) << "already safe";
  EXPECT_EQ(code("model", ResultCode::rolled_back_health), Errc::not_found) << "empty channel";
  EXPECT_EQ(code("image", ResultCode::rolled_back_health), Errc::invalid_argument);
  EXPECT_EQ(code("app", ResultCode::rolled_back_dependency), Errc::invalid_argument);
  EXPECT_EQ(code("app", ResultCode::applied), Errc::invalid_argument);
}

TEST_F(SwitchCoordinatorTest, AStateWithoutNamesUsesTheOnlyPackageOfThatVersion) {
  install(app("1.1.0"), "app-1.3.0");
  install(app("1.3.0"), "app-1.3.0");
  make_current(*app_, app("1.3.0"), "art-0033", app("1.1.0"), "art-0031");
  const auto forget_names = [](StateDocument& document) {
    document.channels["app"].current_name.reset();
    document.channels["app"].safe_name.reset();
  };
  change(forget_names);
  ASSERT_TRUE(coordinator_->roll_back("app", ResultCode::rolled_back_health));
  EXPECT_EQ(running(*app_), app("1.1.0"));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SwitchCoordinatorTest, AConfirmationKeepsTheCurrentAndThePreviousPackage) {
  for (const auto* const version : {"2.0.0", "2.1.0", "2.2.0"}) {
    install(model(version), "model-2.0.0");
  }
  make_current(*model_, model("2.2.0"), "art-0122", model("2.2.0"), "art-0122");
  const auto deleted = coordinator_->on_confirmed("model", model("2.2.0"));
  ASSERT_TRUE(deleted) << deleted.error().message;
  EXPECT_EQ(deleted.value(), (std::vector{model("2.0.0")}));
  EXPECT_EQ(retained(*model_), (std::vector{model("2.2.0"), model("2.1.0")}));
  EXPECT_EQ(store_->document().last_all_safe.at("model"), model("2.2.0").version);
  EXPECT_EQ(store_->document().last_all_safe_names.at("model"), "example-model");
  EXPECT_EQ(store_->document().last_all_safe.at("app"), std::nullopt);
  EXPECT_TRUE(coordinator_->on_confirmed("model", model("2.2.0")).value().empty());
}

TEST_F(SwitchCoordinatorTest, AfterANewNameThePreviousPackageIsTheLastSafeOne) {
  install(model("5.0.0"), "model-2.0.0");
  install(model("2.0.0"), "model-2.0.0");
  const auto renamed = package("other-model", "1.0.0");
  install(renamed, "model-2.0.0");
  make_current(*model_, renamed, "art-0201", renamed, "art-0201");
  set_last_all_safe("1.3.0", "2.0.0");
  const auto deleted = coordinator_->on_confirmed("model", renamed);
  ASSERT_TRUE(deleted) << deleted.error().message;
  const std::vector kept{model("2.0.0"), renamed};
  EXPECT_EQ(retained(*model_), kept);
  // The combination names the confirmed package from here on.
  ASSERT_TRUE(coordinator_->on_confirmed("model", renamed));
  ASSERT_TRUE(coordinator_->ensure_compatible());
  ASSERT_TRUE(coordinator_->on_confirmed("model", renamed));
  EXPECT_EQ(retained(*model_), kept);
}

TEST_F(SwitchCoordinatorTest, TheCombinationIsRecordedOnlyWhenEveryChannelIsSafe) {
  install(app("1.3.0"), "app-1.3.0");
  install(app("1.4.0"), "app-1.4.0");
  install(model("2.0.0"), "model-2.0.0");
  make_current(*app_, app("1.4.0"), "art-0034", app("1.3.0"), "art-0033");
  make_current(*model_, model("2.0.0"), "art-0120", model("2.0.0"), "art-0120");
  set_last_all_safe("1.3.0", "1.0.0");
  ASSERT_TRUE(coordinator_->on_confirmed("model", model("2.0.0")));
  EXPECT_EQ(store_->document().last_all_safe.at("model"), model("1.0.0").version);

  const auto trial = coordinator_->on_confirmed("app", app("1.4.0"));
  ASSERT_FALSE(trial) << "1.4.0 is still in trial";
  EXPECT_EQ(trial.error().code, Errc::invalid_argument);
}

TEST_F(SwitchCoordinatorTest, StartsAStoppedApplicationOnlyWhenOneIsInstalled) {
  services_->set(ActiveState::inactive);
  const auto empty = coordinator_->ensure_compatible();
  ASSERT_TRUE(empty);
  EXPECT_FALSE(empty.value().application_running);
  EXPECT_TRUE(steps_->take().empty());

  install(app("1.3.0"), "app-1.3.0");
  make_current(*app_, app("1.3.0"), "art-0033", app("1.3.0"), "art-0033");
  const auto installed = coordinator_->ensure_compatible();
  ASSERT_TRUE(installed);
  EXPECT_TRUE(installed.value().application_running);
  EXPECT_EQ(steps_->take(), kStart);
}

}  // namespace
}  // namespace phm::runtime::channel
