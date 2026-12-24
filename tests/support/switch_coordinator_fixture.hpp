// SPDX-License-Identifier: Apache-2.0
#pragma once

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

#include "phm/runtime/channel/switch_coordinator.hpp"
#include "support/fake_clock.hpp"

namespace phm::runtime::channel {

namespace fs = std::filesystem;
using service::ActiveState;
using state::ChannelRecord;
using state::ChannelState;
using state::StateDocument;

using Strings = std::vector<std::string>;

inline PackageRef package(std::string name, std::string_view version) {
  return {.name = std::move(name), .version = Version::parse(version).value_or(Version{})};
}
inline PackageRef app(std::string_view version) { return package("example-app", version); }
inline PackageRef model(std::string_view version) { return package("example-model", version); }

inline std::string read(const fs::path& path) {
  std::ifstream file{path, std::ios::binary};
  return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

inline void write(const fs::path& path, std::string_view content) {
  fs::create_directories(path.parent_path());
  std::ofstream{path, std::ios::binary} << content;
}

inline std::string replaced(std::string text, std::string_view from, std::string_view to) {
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
inline const Strings kRestart{"restart app.service"};
inline const Strings kReload{"signal app.service SIGHUP"};
inline const Strings kStart{"start app.service"};
inline const Strings kStop{"stop app.service"};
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

}  // namespace phm::runtime::channel
