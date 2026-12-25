// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/switch_coordinator.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "phm/runtime/state/blocklist.hpp"
#include "support/fake_clock.hpp"

namespace phm::runtime::channel {
namespace {

namespace fs = std::filesystem;
using service::ActiveState;
using state::ChannelRecord;
using state::ChannelState;
using state::StateDocument;

using Strings = std::vector<std::string>;

PackageRef package(std::string name, std::string_view version) {
  return {.name = std::move(name), .version = Version::parse(version).value_or(Version{})};
}
PackageRef app(std::string_view version) { return package("example-app", version); }
PackageRef model(std::string_view version) { return package("example-model", version); }

std::string read(const fs::path& path) {
  std::ifstream file{path, std::ios::binary};
  return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

void write(const fs::path& path, std::string_view content) {
  fs::create_directories(path.parent_path());
  std::ofstream{path, std::ios::binary} << content;
}

std::string replaced(std::string text, std::string_view from, std::string_view to) {
  const auto at = text.find(from);
  return at == std::string::npos ? text : text.replace(at, from.size(), to);
}

// The steps of the units under test, in order, and the step that has to fail.
class Steps {
 public:
  Expected<Done> add(std::string entry) {
    const bool fails = entry == fail_at_;
    log_.push_back(std::move(entry));
    return fails ? make_error(Errc::io_failed, "stopped at " + fail_at_) : Expected<Done>{Done{}};
  }
  void fail_at(std::string entry) { fail_at_ = std::move(entry); }
  // Returns the log and starts a new one.
  Strings take() { return std::exchange(log_, {}); }

 private:
  Strings log_;
  std::string fail_at_;
};

// Fails the rename of `current`, or the directory sync after it.
class InterruptedLinkOps final : public LinkOps {
 public:
  explicit InterruptedLinkOps(Steps& steps) : steps_{steps} {}

  Expected<Done> copy_file(const fs::path& from, const fs::path& to, fs::perms mode) override {
    return posix_->copy_file(from, to, mode);
  }
  Expected<Done> create_symlink(const fs::path& target, const fs::path& link) override {
    return posix_->create_symlink(target, link);
  }
  Expected<Done> rename(const fs::path& from, const fs::path& to) override {
    if (to.filename() != "current") {
      return posix_->rename(from, to);
    }
    if (auto step = steps_.get().add("rename"); !step) {
      return step;
    }
    renamed_ = true;
    return posix_->rename(from, to);
  }
  Expected<Done> sync_directory(const fs::path& dir) override {
    if (std::exchange(renamed_, false)) {
      if (auto step = steps_.get().add("sync"); !step) {
        return step;
      }
    }
    return posix_->sync_directory(dir);
  }

 private:
  std::reference_wrapper<Steps> steps_;
  bool renamed_ = false;
  std::unique_ptr<LinkOps> posix_ = make_posix_link_ops();
};

class FakeServices final : public service::ServiceManager {
 public:
  explicit FakeServices(Steps& steps) : steps_{steps} {}

  Expected<Done> start(std::string_view unit) override { return run("start", unit, true); }
  Expected<Done> stop(std::string_view unit) override { return run("stop", unit, false); }
  Expected<Done> restart(std::string_view unit) override { return run("restart", unit, true); }
  Expected<Done> send_signal(std::string_view unit, std::string_view signal) override {
    return steps_.get().add("signal " + std::string{unit} + " " + std::string{signal});
  }
  Expected<service::ServiceStatus> status(std::string_view /*unit*/) override {
    return service::ServiceStatus{.active_state = state_, .n_restarts = 0};
  }
  void set(ActiveState state) { state_ = state; }

 private:
  Expected<Done> run(std::string_view verb, std::string_view unit, bool runs) {
    auto done = steps_.get().add(std::string{verb} + " " + std::string{unit});
    if (done) {
      state_ = runs ? ActiveState::active : ActiveState::inactive;
    }
    return done;
  }

  std::reference_wrapper<Steps> steps_;
  ActiveState state_ = ActiveState::active;
};

// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp)
const Strings kRestart{"restart app.service"};
const Strings kReload{"signal app.service SIGHUP"};
const Strings kStart{"start app.service"};
const Strings kStop{"stop app.service"};
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp)

class SwitchCoordinatorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (fs::temp_directory_path() / "switch-coordinator-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    for (const auto* const name : {"app", "model", "staging"}) {
      fs::create_directories(directory_ / name);
    }
    write(directory_ / "shipped.json",
          R"({"format_version":1,"channels":{"image":"4.0.0","app":null,"model":null}})");
    restart_updater();
  }

  void TearDown() override {
    std::error_code error;
    fs::remove_all(directory_, error);
    EXPECT_FALSE(error);
  }

  // New objects on the same files, as after a restart of the updater.
  void restart_updater() {
    steps_ = std::make_unique<Steps>();
    services_ = std::make_unique<FakeServices>(*steps_);
    const std::vector<config::ChannelSettings> channels{
        {.name = "image", .kind = ChannelKind::image, .root_dir = {}},
        {.name = "app", .kind = ChannelKind::application, .root_dir = directory_ / "app"},
        {.name = "model", .kind = ChannelKind::model, .root_dir = directory_ / "model"}};
    app_ = open_channel("app", ChannelKind::application);
    model_ = open_channel("model", ChannelKind::model);
    store_.reset();
    auto store = state::StateStore::open({.state_file = directory_ / "state.json",
                                          .shipped_versions_file = directory_ / "shipped.json",
                                          .channels = channels},
                                         clock_);
    ASSERT_TRUE(store) << store.error().message;
    store_ = std::move(store).value();
    check_ = std::make_unique<ManifestCombinationCheck>(
        std::vector{channels.at(1), channels.at(2)}, Version{.major = 4, .minor = 0, .patch = 0});
    coordinator_ = std::make_unique<SwitchCoordinator>(
        CoordinatorSettings{.application_unit = "app.service",
                            .model_reload_signal = "SIGHUP",
                            .channel_order = {"image", "app", "model"}},
        CoordinatorDependencies{.channels = {*model_, *app_},
                                .store = *store_,
                                .clock = clock_,
                                .combination_check = *check_,
                                .services = *services_,
                                .verify_installed = [this](const DirectoryChannel& channel,
                                                           const PackageRef& installed) {
                                  return verify(channel.package_dir(installed));
                                }});
  }

  // Stands for the signature and digest checks: every file has known bytes.
  Expected<InstalledPackageState> verify(const fs::path& root) {
    ++verifications_;
    const auto signature = read(root / "manifest.json.sig");
    if (signature == "unreadable") {
      return make_error(Errc::io_failed, "cannot read the package");
    }
    if (signature == "revoked") {
      return InstalledPackageState::untrusted;
    }
    const auto payload = fs::exists(root / "bin") ? root / "bin/example-app" : root / "model.bin";
    return signature == "signature" && fs::exists(payload) && fs::is_empty(payload)
               ? InstalledPackageState::trusted
               : InstalledPackageState::damaged;
  }

  static void sign(const DirectoryChannel& channel, const PackageRef& package,
                   std::string_view signature) {
    write(channel.package_dir(package) / "manifest.json.sig", signature);
  }

  std::unique_ptr<DirectoryChannel> open_channel(const std::string& name, ChannelKind kind) {
    auto opened = DirectoryChannel::open({.name = name,
                                          .kind = kind,
                                          .root_dir = directory_ / name,
                                          .staging_dir = directory_ / "staging"},
                                         std::make_unique<InterruptedLinkOps>(*steps_));
    EXPECT_TRUE(opened) << (opened ? "" : opened.error().message);
    return opened ? std::move(opened).value() : nullptr;
  }

  // The manifest of a package: its own fixture, or another one with this version.
  static std::string manifest(const PackageRef& package, const std::string& fixture) {
    const auto version = fixture.substr(fixture.rfind('-') + 1);
    auto text = read(fs::path{PHM_RUNTIME_FIXTURE_DIR} / "directory_channel" / (fixture + ".json"));
    text = replaced(text, '"' + version + '"', '"' + package.version.to_string() + '"');
    text = replaced(text, "\"example-app\"", '"' + package.name + '"');
    return replaced(text, "\"example-model\"", '"' + package.name + '"');
  }

  static void write_package(const fs::path& root, const fs::path& payloads,
                            const PackageRef& package, const std::string& fixture) {
    write(root / "manifest.json", manifest(package, fixture));
    write(root / "manifest.json.sig", "signature");
    if (fixture.starts_with("app")) {
      write(payloads / "bin/example-app", "");
      fs::permissions(payloads / "bin/example-app",
                      fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                          fs::perms::others_read | fs::perms::others_exec);
    } else {
      write(payloads / "model.bin", "");
    }
  }

  [[nodiscard]] DirectoryChannel& channel(const std::string& fixture) const {
    return fixture.starts_with("app") ? *app_ : *model_;
  }

  void install(const PackageRef& package, const std::string& fixture) const {
    const auto root = channel(fixture).package_dir(package);
    write_package(root, root, package, fixture);
  }

  void stage(const PackageRef& package, const std::string& fixture) const {
    const auto root =
        directory_ / "staging" / channel(fixture).name() / package.version.to_string();
    write_package(root, root / "files", package, fixture);
  }

  void change(const std::function<void(StateDocument&)>& edit) const {
    const auto written = store_->update([&](const StateDocument& current) {
      auto next = current;
      edit(next);
      return Expected<StateDocument>{std::move(next)};
    });
    ASSERT_TRUE(written) << written.error().message;
  }

  // Points the channel at an installed package and records it.
  void make_current(DirectoryChannel& channel, const PackageRef& current,
                    const std::string& artifact_id, const PackageRef& safe,
                    const std::string& safe_artifact_id) const {
    ASSERT_TRUE(channel.roll_back_to(current));
    change([&](StateDocument& document) {
      auto& record = document.channels[channel.name()];
      record.state = current == safe ? ChannelState::confirmed : ChannelState::trial;
      record.current = current.version;
      record.current_name = current.name;
      record.current_artifact_id = artifact_id;
      record.safe = safe.version;
      record.safe_name = safe.name;
      record.safe_artifact_id = safe_artifact_id;
    });
    steps_->take();
  }

  void set_last_all_safe(std::string_view app_version, std::string_view model_version) const {
    change([&](StateDocument& document) {
      document.last_all_safe["app"] = Version::parse(app_version);
      document.last_all_safe["model"] = Version::parse(model_version);
      document.last_all_safe_names = {{"app", "example-app"}, {"model", "example-model"}};
    });
  }

  // app 1.4.0 is in trial and carries model 2.1.0, which app 1.3.0 cannot run.
  void prepare_dependent_rollback(bool has_old_model) {
    install(app("1.3.0"), "app-1.3.0");
    install(app("1.4.0"), "app-1.4.0");
    install(model("2.1.0"), "model-2.1.0");
    if (has_old_model) {
      install(model("2.0.0"), "model-2.0.0");
    }
    make_current(*app_, app("1.4.0"), "art-0034", app("1.3.0"), "art-0033");
    make_current(*model_, model("2.1.0"), "art-0121", model("2.1.0"), "art-0121");
    set_last_all_safe("1.3.0", "2.0.0");
  }

  // 1.3.0 is in trial, 1.2.0 was replaced during its trial, and 1.1.0 is safe.
  void prepare_three_applications() const {
    for (const auto* const version : {"1.1.0", "1.2.0", "1.3.0"}) {
      install(app(version), "app-1.3.0");
    }
    change([](StateDocument& document) {
      document.unacknowledged_results.clear();
      document.blocklist.clear();
      document.channels["app"] = {};
      document.channels["app"].kind = ChannelKind::application;
    });
    make_current(*app_, app("1.3.0"), "art-0033", app("1.1.0"), "art-0031");
  }

  void begin_switch(DirectoryChannel& channel, const PackageRef& target,
                    const std::string& artifact_id) const {
    change([&](StateDocument& document) {
      auto& record = document.channels[channel.name()];
      record.state = ChannelState::switching;
      record.target = target.version;
      record.target_name = target.name;
      record.target_artifact_id = artifact_id;
    });
  }

  [[nodiscard]] const ChannelRecord& record(const std::string& name) const {
    return store_->document().channels.at(name);
  }
  // "channel artifact version code [detail]" for each result.
  [[nodiscard]] Strings results() const {
    Strings found;
    for (const auto& result : store_->document().unacknowledged_results) {
      found.push_back(result.channel + " " + result.artifact_id + " " + result.version.to_string() +
                      " " + std::string{to_string(result.code)} +
                      (result.detail ? " " + *result.detail : ""));
    }
    return found;
  }
  static std::optional<PackageRef> running(const DirectoryChannel& channel) {
    const auto package = channel.running_package();
    return package ? package.value() : std::nullopt;
  }
  static std::vector<PackageRef> retained(const DirectoryChannel& channel) {
    const auto packages = channel.retained_packages();
    return packages ? packages.value() : std::vector<PackageRef>{};
  }

  // Tests read and change these directly.
  // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
  fs::path directory_;
  test::FakeClock clock_;
  std::unique_ptr<Steps> steps_;
  std::unique_ptr<FakeServices> services_;
  std::unique_ptr<DirectoryChannel> app_;
  std::unique_ptr<DirectoryChannel> model_;
  std::unique_ptr<state::StateStore> store_;
  std::unique_ptr<ManifestCombinationCheck> check_;
  std::unique_ptr<SwitchCoordinator> coordinator_;
  int verifications_ = 0;
  // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
};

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
