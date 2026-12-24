// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <cstdint>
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

#include "phm/runtime/channel/directory_channel.hpp"

namespace phm::runtime::channel {
namespace {

namespace fs = std::filesystem;

// Only running out of memory could make these throw.
// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp)
const PackageRef kOld{.name = "example-model", .version = {.major = 2, .minor = 1, .patch = 0}};
const PackageRef kNew{.name = "example-model", .version = {.major = 2, .minor = 2, .patch = 0}};
const PackageRef kOther{.name = "other-model", .version = {.major = 2, .minor = 2, .patch = 0}};
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp)

// What the fake file system steps did, and the call that has to fail.
struct Steps {
  std::vector<std::string> log;
  std::size_t calls = 0;
  std::size_t fail_at = 0;  // counts from 1; 0 never fails
};

class RecordingLinkOps final : public LinkOps {
 public:
  RecordingLinkOps(Steps& steps, fs::path root) : steps_{steps}, root_{std::move(root)} {}

  Expected<Done> copy_file(const fs::path& from, const fs::path& to, fs::perms mode) override {
    return step("copy " + shown(to), [&] { return posix_->copy_file(from, to, mode); });
  }
  Expected<Done> create_symlink(const fs::path& target, const fs::path& link) override {
    return step("symlink " + target.string() + " " + shown(link),
                [&] { return posix_->create_symlink(target, link); });
  }
  Expected<Done> rename(const fs::path& from, const fs::path& to) override {
    return step("rename " + shown(from) + " " + shown(to),
                [&] { return posix_->rename(from, to); });
  }
  Expected<Done> sync_directory(const fs::path& dir) override {
    return step("sync " + shown(dir), [&] { return posix_->sync_directory(dir); });
  }

 private:
  Expected<Done> step(std::string entry, const std::function<Expected<Done>()>& run) {
    auto& steps = steps_.get();
    if (++steps.calls == steps.fail_at) {
      return make_error(Errc::io_failed, "stopped at " + entry);
    }
    steps.log.push_back(std::move(entry));
    return run();
  }
  [[nodiscard]] std::string shown(const fs::path& path) const {
    return path.lexically_relative(root_).string();
  }

  std::reference_wrapper<Steps> steps_;
  fs::path root_;
  std::unique_ptr<LinkOps> posix_ = make_posix_link_ops();
};

std::string read(const fs::path& path) {
  std::ifstream file{path, std::ios::binary};
  return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

void write(const fs::path& path, std::string_view content) {
  fs::create_directories(path.parent_path());
  std::ofstream{path, std::ios::binary} << content;
}

std::string model_manifest(const PackageRef& package, std::string_view path = "weights/model.bin") {
  return R"({"schema_version":1,"channel":"model","runtime_contract":3,"model":{"model_id":")" +
         package.name + R"(","version":")" + package.version.to_string() + R"(","path":")" +
         std::string{path} +
         R"(","sha256":"88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589"},)"
         R"("input":{"feature_contract":{"feature_set_version":2}}})";
}

class DirectoryChannelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (fs::temp_directory_path() / "directory-channel-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    fs::create_directories(root());
    fs::create_directories(staging());
  }

  void TearDown() override {
    if (!directory_.empty()) {
      std::error_code error;
      fs::remove_all(directory_, error);
      EXPECT_FALSE(error);
    }
  }

  [[nodiscard]] fs::path root() const { return directory_ / "model"; }
  [[nodiscard]] fs::path staging() const { return directory_ / "staging"; }
  [[nodiscard]] fs::path staged(const PackageRef& package) const {
    return staging() / "model" / package.version.to_string();
  }
  [[nodiscard]] fs::path installed(const PackageRef& package) const {
    return root() / "versions" / package.directory_name();
  }
  [[nodiscard]] std::string link() const { return fs::read_symlink(root() / "current").string(); }
  [[nodiscard]] Steps& steps() { return steps_; }

  void stage(const PackageRef& package) const {
    fs::remove_all(staged(package));
    write(staged(package) / "manifest.json", model_manifest(package));
    write(staged(package) / "manifest.json.sig", "signature of " + package.directory_name());
    write(staged(package) / "files/weights/model.bin", package.directory_name());
    write(staged(package) / ".identity", "not part of the package");
  }

  [[nodiscard]] std::unique_ptr<DirectoryChannel> open() {
    auto channel = DirectoryChannel::open(
        {.name = "model", .kind = ChannelKind::model, .root_dir = root(), .staging_dir = staging()},
        std::make_unique<RecordingLinkOps>(steps_, root()));
    if (!channel) {
      ADD_FAILURE() << channel.error().message;
      return nullptr;
    }
    return std::move(channel).value();
  }

  [[nodiscard]] static PackageRef application(std::uint32_t minor) {
    return {.name = "example-app", .version = {.major = 1, .minor = minor, .patch = 0}};
  }

  void stage_application(const std::string& version, const std::string& mode = "0755") const {
    const auto directory = staging() / "app" / version;
    const std::string digest(64, 'a');
    write(directory / "manifest.json",
          R"({"channel":"app","name":"example-app","version":")" + version +
              R"(","runtime_contract":{"min":1,"max":3},"feature_set_version":[1],)" +
              R"("min_os_version":"4.0.0","entrypoint":"bin/run","files":[)" +
              R"({"path":"bin/run","sha256":")" + digest + R"(","size":3,"mode":")" + mode +
              R"("},{"path":"share/config.json","sha256":")" + digest +
              R"(","size":2,"mode":"0644"}]})");
    write(directory / "manifest.json.sig", "signature");
    write(directory / "files/bin/run", "run");
    write(directory / "files/share/config.json", "{}");
  }

  [[nodiscard]] std::unique_ptr<DirectoryChannel> open_application() {
    auto channel = DirectoryChannel::open({.name = "app",
                                           .kind = ChannelKind::application,
                                           .root_dir = root(),
                                           .staging_dir = staging()},
                                          std::make_unique<RecordingLinkOps>(steps_, root()));
    if (!channel) {
      ADD_FAILURE() << channel.error().message;
      return nullptr;
    }
    return std::move(channel).value();
  }

  // A channel that runs kOld.
  [[nodiscard]] std::unique_ptr<DirectoryChannel> open_with_old() {
    auto channel = open();
    stage(kOld);
    EXPECT_TRUE(channel->switch_to(kOld));
    fs::remove_all(staged(kOld));
    steps_ = {};
    return channel;
  }

  // The manifest, the signature and the payload all belong to the package.
  void expect_complete(const PackageRef& package) const {
    EXPECT_EQ(read(installed(package) / "manifest.json"), model_manifest(package));
    EXPECT_EQ(read(installed(package) / "manifest.json.sig"),
              "signature of " + package.directory_name());
    EXPECT_EQ(read(installed(package) / "weights/model.bin"), package.directory_name());
  }

  static void expect_running(const DirectoryChannel& channel,
                             const std::optional<PackageRef>& package) {
    const auto running = channel.running_package();
    ASSERT_TRUE(running) << running.error().message;
    EXPECT_EQ(running.value(), package);
  }

  static void expect_error(const Expected<Done>& result, Errc code) {
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, code) << result.error().message;
  }

 private:
  fs::path directory_;
  Steps steps_;
};

TEST_F(DirectoryChannelTest, FirstInstallationPutsFilesNextToTheManifest) {
  const auto channel = open();
  EXPECT_EQ(channel->name(), "model");
  EXPECT_EQ(channel->kind(), ChannelKind::model);
  expect_running(*channel, std::nullopt);

  stage(kNew);
  const auto switched = channel->switch_to(kNew);
  ASSERT_TRUE(switched) << switched.error().message;
  expect_running(*channel, kNew);
  EXPECT_EQ(link(), "versions/example-model-2.2.0");
  expect_complete(kNew);
  EXPECT_EQ(channel->package_dir(kNew), installed(kNew));
  EXPECT_FALSE(fs::exists(installed(kNew) / ".identity"));
}

TEST_F(DirectoryChannelTest, SwitchRenamesATemporaryLinkOverCurrent) {
  const auto channel = open_with_old();
  stage(kNew);
  ASSERT_TRUE(channel->switch_to(kNew));
  EXPECT_EQ(steps().log, (std::vector<std::string>{
                             "copy .partial/example-model-2.2.0/manifest.json",
                             "copy .partial/example-model-2.2.0/manifest.json.sig",
                             "copy .partial/example-model-2.2.0/weights/model.bin",
                             "sync .partial/example-model-2.2.0",
                             "sync .partial/example-model-2.2.0/weights",
                             "rename .partial/example-model-2.2.0 versions/example-model-2.2.0",
                             "sync versions",
                             "symlink versions/example-model-2.2.0 .current.new",
                             "sync .",
                             "rename .current.new current",
                             "sync .",
                         }));
  EXPECT_EQ(link(), "versions/example-model-2.2.0");
  expect_complete(kOld);
}

// Stops at every step in turn. The link must always select one complete
// package, and the same switch must finish in the same process and after a restart.
// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DirectoryChannelTest, InterruptedSwitchKeepsACompletePackageAndCanBeRepeated) {
  constexpr std::size_t kSteps = 11;
  for (const bool restart : {false, true}) {
    for (std::size_t step = 1; step <= kSteps; ++step) {
      SCOPED_TRACE(testing::Message() << "step " << step << (restart ? ", restart" : ""));
      fs::remove_all(root());
      fs::create_directories(root());
      auto channel = open_with_old();
      stage(kNew);
      steps().fail_at = step;
      expect_error(channel->switch_to(kNew), Errc::io_failed);
      EXPECT_EQ(steps().calls, step);
      const bool renamed = step == kSteps;
      expect_running(*channel, renamed ? kNew : kOld);
      expect_complete(renamed ? kNew : kOld);

      steps() = {};
      if (restart) {
        channel = open();
        EXPECT_FALSE(fs::exists(fs::symlink_status(root() / ".current.new")));
        EXPECT_FALSE(fs::exists(root() / ".partial"));
      }
      const auto repeated = channel->switch_to(kNew);
      ASSERT_TRUE(repeated) << repeated.error().message;
      expect_running(*channel, kNew);
      expect_complete(kNew);
      EXPECT_EQ(steps().log.back(), "sync .");
    }
  }
}

TEST_F(DirectoryChannelTest, InstalledPackageDoesNotNeedItsStagedCopy) {
  const auto channel = open_with_old();
  stage(kNew);
  ASSERT_TRUE(channel->switch_to(kNew));
  fs::remove_all(staged(kNew));
  expect_complete(kNew);
  EXPECT_TRUE(channel->switch_to(kNew));
  EXPECT_TRUE(channel->switch_to(kOld));
  expect_running(*channel, kOld);
  EXPECT_TRUE(channel->roll_back_to(kNew));
  expect_running(*channel, kNew);
}

// Staging accepts only files with one link, and writes to a staged file must
// not reach the installed one.
TEST_F(DirectoryChannelTest, InstalledFilesAreReadableCopies) {
  const auto channel = open();
  stage(kNew);
  fs::permissions(staged(kNew) / "files/weights/model.bin", fs::perms::owner_read);
  ASSERT_TRUE(channel->switch_to(kNew));
  EXPECT_EQ(fs::hard_link_count(staged(kNew) / "manifest.json"), 1U);
  EXPECT_EQ(fs::hard_link_count(staged(kNew) / "files/weights/model.bin"), 1U);
  constexpr auto kReadable = fs::perms::owner_read | fs::perms::owner_write |
                             fs::perms::group_read | fs::perms::others_read;
  for (const auto* file : {"manifest.json", "manifest.json.sig", "weights/model.bin"}) {
    EXPECT_EQ(fs::status(installed(kNew) / file).permissions(), kReadable) << file;
  }
}

TEST_F(DirectoryChannelTest, ApplicationFilesGetTheModesOfTheManifest) {
  using fs::perms;
  constexpr auto kRegular =
      perms::owner_read | perms::owner_write | perms::group_read | perms::others_read;
  constexpr auto kExecutable =
      kRegular | perms::owner_exec | perms::group_exec | perms::others_exec;
  auto channel = open_application();
  stage_application("1.3.0");
  ASSERT_TRUE(channel->switch_to(application(3)));
  stage_application("1.4.0");
  fs::permissions(staging() / "app/1.4.0/files/bin/run", perms::owner_read);

  // Setting the mode is part of the copy: when it fails, the switch does not start.
  steps() = {.log = {}, .calls = 0, .fail_at = 3};
  expect_error(channel->switch_to(application(4)), Errc::io_failed);
  expect_running(*channel, application(3));

  steps() = {};
  ASSERT_TRUE(channel->switch_to(application(4)));
  const auto package = channel->package_dir(application(4));
  EXPECT_EQ(fs::status(package / "bin/run").permissions(), kExecutable);
  EXPECT_EQ(fs::status(package / "share/config.json").permissions(), kRegular);
  EXPECT_EQ(fs::status(package / "manifest.json").permissions(), kRegular);

  // An installed package that lost its modes would not start.
  fs::permissions(channel->package_dir(application(3)) / "bin/run", kRegular);
  expect_error(channel->roll_back_to(application(3)), Errc::parse_failed);
  expect_running(*channel, application(4));
}

TEST_F(DirectoryChannelTest, RefusesAnApplicationFileModeThatIsNotAllowed) {
  const auto channel = open_application();
  stage_application("1.4.0", "4755");
  expect_error(channel->switch_to(application(4)), Errc::parse_failed);
  expect_running(*channel, std::nullopt);
}

TEST_F(DirectoryChannelTest, StagedPackageReplacesADamagedInstalledCopy) {
  const auto channel = open_with_old();
  for (const auto* damaged : {"weights/model.bin", "manifest.json.sig", "manifest.json"}) {
    SCOPED_TRACE(damaged);
    stage(kNew);
    ASSERT_TRUE(channel->switch_to(kNew));
    ASSERT_TRUE(channel->roll_back_to(kOld));
    write(installed(kNew) / damaged, "damaged");
    ASSERT_TRUE(channel->switch_to(kNew));
    expect_running(*channel, kNew);
    expect_complete(kNew);
    ASSERT_TRUE(channel->roll_back_to(kOld));
  }
}

TEST_F(DirectoryChannelTest, OpenRepairsTheModeOfTheVersionsDirectory) {
  fs::create_directory(root() / "versions");
  fs::permissions(root() / "versions", fs::perms::owner_all);
  ASSERT_NE(open(), nullptr);
  EXPECT_NE(fs::status(root() / "versions").permissions() & fs::perms::others_exec,
            fs::perms::none);
}

TEST_F(DirectoryChannelTest, PackagesWithTheSameVersionStaySeparate) {
  const auto channel = open();
  stage(kNew);
  ASSERT_TRUE(channel->switch_to(kNew));
  stage(kOther);
  ASSERT_TRUE(channel->switch_to(kOther));
  expect_running(*channel, kOther);
  expect_complete(kNew);
  expect_complete(kOther);
}

// A release name may start with a dot. It must never pass for a temporary entry.
// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DirectoryChannelTest, NameWithALeadingDotIsAnOrdinaryPackage) {
  const PackageRef dotted{.name = '.' + kNew.name, .version = kNew.version};
  auto channel = open();
  stage(dotted);
  ASSERT_TRUE(channel->switch_to(dotted));
  channel = open();
  expect_running(*channel, dotted);
  expect_complete(dotted);

  stage(kNew);
  ASSERT_TRUE(channel->switch_to(kNew));
  expect_complete(dotted);
  channel = open();
  expect_complete(dotted);
  expect_complete(kNew);

  ASSERT_TRUE(channel->roll_back_to(dotted));
  ASSERT_TRUE(channel->remove(kNew));
  expect_running(*channel, dotted);
  expect_complete(dotted);
}

TEST_F(DirectoryChannelTest, RefusesAnotherPackageUnderAnInstalledName) {
  const auto channel = open();
  stage(kNew);
  ASSERT_TRUE(channel->switch_to(kNew));
  fs::remove_all(staged(kNew));
  stage(kNew);
  write(staged(kNew) / "files/model.bin", "other content");
  write(staged(kNew) / "manifest.json", model_manifest(kNew, "model.bin"));
  expect_error(channel->switch_to(kNew), Errc::invalid_argument);
  expect_running(*channel, kNew);
  expect_complete(kNew);
}

TEST_F(DirectoryChannelTest, RefusesAnIncompleteOrMisnamedStagedPackage) {
  const auto channel = open_with_old();
  expect_error(channel->switch_to(kNew), Errc::not_found);

  stage(kNew);
  expect_error(channel->switch_to(kOther), Errc::parse_failed);
  for (const auto* missing : {"manifest.json", "manifest.json.sig", "files/weights/model.bin"}) {
    SCOPED_TRACE(missing);
    stage(kNew);
    fs::remove(staged(kNew) / missing);
    expect_error(channel->switch_to(kNew), Errc::parse_failed);
  }

  stage(kNew);
  fs::remove(staged(kNew) / "files/weights/model.bin");
  fs::create_symlink(installed(kOld) / "weights/model.bin",
                     staged(kNew) / "files/weights/model.bin");
  expect_error(channel->switch_to(kNew), Errc::parse_failed);

  for (const auto* reserved : {"manifest.json", "manifest.json.sig/model.bin"}) {
    SCOPED_TRACE(reserved);
    stage(kNew);
    write(staged(kNew) / "files" / reserved, "payload");
    write(staged(kNew) / "manifest.json", model_manifest(kNew, reserved));
    expect_error(channel->switch_to(kNew), Errc::parse_failed);
  }
  expect_running(*channel, kOld);
  EXPECT_FALSE(fs::exists(installed(kNew)));
}

TEST_F(DirectoryChannelTest, RefusesAnIncompleteInstalledPackage) {
  const auto channel = open_with_old();
  stage(kNew);
  ASSERT_TRUE(channel->switch_to(kNew));
  fs::remove(installed(kOld) / "weights/model.bin");
  expect_error(channel->roll_back_to(kOld), Errc::parse_failed);
  expect_running(*channel, kNew);

  // Deleting the damaged package makes room for a fresh copy.
  ASSERT_TRUE(channel->remove(kOld));
  stage(kOld);
  EXPECT_TRUE(channel->switch_to(kOld));
  expect_complete(kOld);
}

TEST_F(DirectoryChannelTest, ReportsAnUnexpectedCurrentEntryAndKeepsIt) {
  const auto channel = open();
  stage(kNew);
  const auto current = root() / "current";
  for (const auto* target : {"versions/latest", "versions/2.2.0", "versions/example-model-2.2.0/",
                             "../model/versions/example-model-2.2.0"}) {
    SCOPED_TRACE(target);
    fs::remove(current);
    fs::create_symlink(target, current);
    const auto running = channel->running_package();
    ASSERT_FALSE(running);
    EXPECT_EQ(running.error().code, Errc::parse_failed);
    expect_error(channel->switch_to(kNew), Errc::parse_failed);
    EXPECT_EQ(link(), target);
  }
  fs::remove(current);
  fs::create_directory(current);
  expect_error(channel->switch_to(kNew), Errc::parse_failed);
}

TEST_F(DirectoryChannelTest, RemovesOnlyPackagesThatAreNotCurrent) {
  const auto channel = open_with_old();
  expect_error(channel->remove(kOld), Errc::invalid_argument);
  expect_complete(kOld);
  stage(kNew);
  ASSERT_TRUE(channel->switch_to(kNew));
  steps() = {};
  steps().fail_at = 3;
  expect_error(channel->remove(kOld), Errc::io_failed);
  EXPECT_FALSE(fs::exists(installed(kOld)));
  steps() = {};
  EXPECT_TRUE(channel->remove(kOld));
  EXPECT_TRUE(channel->remove(kOld));
  expect_error(channel->roll_back_to(kOld), Errc::not_found);
  expect_running(*channel, kNew);
}

TEST_F(DirectoryChannelTest, RejectsNamesThatLeaveTheChannel) {
  const auto channel = open();
  const PackageRef outside{.name = "../outside", .version = {.major = 1, .minor = 0, .patch = 0}};
  expect_error(channel->switch_to(outside), Errc::invalid_argument);
  expect_error(channel->roll_back_to(outside), Errc::invalid_argument);
  expect_error(channel->remove(outside), Errc::invalid_argument);
}

TEST_F(DirectoryChannelTest, OpenRequiresADirectoryChannelAndExistingDirectories) {
  const auto code = [&](std::string name, ChannelKind kind, const fs::path& channel_root,
                        const fs::path& staging_dir) {
    const auto channel = DirectoryChannel::open({.name = std::move(name),
                                                 .kind = kind,
                                                 .root_dir = channel_root,
                                                 .staging_dir = staging_dir});
    return channel ? std::nullopt : std::optional{channel.error().code};
  };
  EXPECT_EQ(code("model", ChannelKind::image, root(), staging()), Errc::invalid_argument);
  EXPECT_EQ(code("..", ChannelKind::model, root(), staging()), Errc::invalid_argument);
  EXPECT_EQ(code("model", ChannelKind::model, root() / "missing", staging()), Errc::config_invalid);
  EXPECT_EQ(code("model", ChannelKind::model, root(), staging() / "missing"), Errc::config_invalid);
  EXPECT_EQ(code("model", ChannelKind::model, root(), staging()), std::nullopt);
}

}  // namespace
}  // namespace phm::runtime::channel
