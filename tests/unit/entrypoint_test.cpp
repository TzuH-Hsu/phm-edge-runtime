// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/service/entrypoint.hpp"

#include <gtest/gtest.h>

#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

#include "phm/runtime/channel/directory_channel.hpp"
#include "posix/run_command.hpp"
#include "support/invalid_entrypoints.hpp"

namespace phm::runtime::service {
namespace {

namespace fs = std::filesystem;

void write(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream{path, std::ios::binary} << content;
}

PackageRef package(std::uint32_t minor) {
  return {.name = "example-app", .version = {.major = 1, .minor = minor, .patch = 0}};
}

std::string program(const std::string& text) {
  return "#!/bin/sh\necho \"" + text +
         " $PHM_PACKAGE_NAME $PHM_PACKAGE_VERSION $1 $(basename \"$PHM_PACKAGE_DIR\")\"\n";
}

std::string manifest(const PackageRef& package, const std::string& entrypoint) {
  const std::string digest(64, 'a');
  return R"({"channel":"app","name":")" + package.name + R"(","version":")" +
         package.version.to_string() +
         R"(","runtime_contract":{"min":1,"max":3},"feature_set_version":[1],)" +
         R"("min_os_version":"4.0.0","entrypoint":)" + entrypoint +
         R"(,"files":[{"path":"bin/run","sha256":")" + digest + R"(","size":)" +
         std::to_string(program(package.version.to_string()).size()) + R"(,"mode":"0755"}]})";
}

class EntrypointTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (fs::temp_directory_path() / "entrypoint-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    fs::create_directories(root());
    fs::create_directories(directory_ / "staging");
    auto channel = channel::DirectoryChannel::open({.name = "app",
                                                    .kind = ChannelKind::application,
                                                    .root_dir = root(),
                                                    .staging_dir = directory_ / "staging"});
    ASSERT_TRUE(channel) << channel.error().message;
    channel_ = std::move(channel).value();
  }

  void TearDown() override {
    std::error_code error;
    fs::remove_all(directory_, error);
    EXPECT_FALSE(error);
  }

  [[nodiscard]] fs::path root() const { return directory_ / "app"; }
  [[nodiscard]] fs::path installed(std::uint32_t minor) const {
    return channel_->package_dir(package(minor));
  }

  // Installs the package and makes it current.
  void switch_to(std::uint32_t minor) const {
    const auto version = package(minor).version.to_string();
    const auto staged = directory_ / "staging/app" / version;
    write(staged / "manifest.json", manifest(package(minor), R"("bin/run")"));
    write(staged / "manifest.json.sig", "signature");
    write(staged / "files/bin/run", program(version));
    const auto switched = channel_->switch_to(package(minor));
    ASSERT_TRUE(switched) << switched.error().message;
  }

  void expect_refused(Errc code, int exit_status) const {
    const auto resolved = resolve_entrypoint(root());
    ASSERT_FALSE(resolved);
    EXPECT_EQ(resolved.error().code, code) << resolved.error().message;
    const auto started = start();
    ASSERT_FALSE(started);
    EXPECT_NE(started.error().message.find("exit status " + std::to_string(exit_status) +
                                           ": phm-run-application: "),
              std::string::npos)
        << started.error().message;
  }

  // What the service manager does for every start of the application unit.
  [[nodiscard]] Expected<posix::CommandOutput> start() const {
    return posix::run_command({PHM_TEST_LAUNCHER, root().string(), "argument"});
  }

 private:
  fs::path directory_;
  std::unique_ptr<channel::DirectoryChannel> channel_;
};

TEST_F(EntrypointTest, EveryStartRunsTheCurrentPackage) {
  switch_to(3);
  auto started = start();
  ASSERT_TRUE(started) << started.error().message;
  EXPECT_EQ(started.value().standard_output,
            "1.3.0 example-app 1.3.0 argument example-app-1.3.0\n");
  switch_to(4);
  started = start();
  ASSERT_TRUE(started) << started.error().message;
  EXPECT_EQ(started.value().standard_output,
            "1.4.0 example-app 1.4.0 argument example-app-1.4.0\n");
}

TEST_F(EntrypointTest, ASwitchAfterTheResolutionDoesNotChangeTheResult) {
  switch_to(3);
  const auto resolved = resolve_entrypoint(root());
  ASSERT_TRUE(resolved) << resolved.error().message;
  switch_to(4);
  EXPECT_EQ(resolved.value().package, package(3));
  EXPECT_EQ(resolved.value().package_dir, installed(3));
  EXPECT_EQ(resolved.value().entrypoint, installed(3) / "bin/run");
}

TEST_F(EntrypointTest, ReportsAMissingPackage) {
  expect_refused(Errc::not_found, 66);
  switch_to(3);
  fs::remove(installed(3) / "manifest.json");
  expect_refused(Errc::not_found, 66);
}

TEST_F(EntrypointTest, RefusesAnEntrypointThatIsNotAListedNormalPath) {
  switch_to(3);
  for (const auto& entrypoint : test::kInvalidEntrypoints) {
    SCOPED_TRACE(entrypoint);
    write(installed(3) / "manifest.json", manifest(package(3), std::string{entrypoint}));
    expect_refused(Errc::parse_failed, 65);
  }
  write(installed(3) / "manifest.json", "{");
  expect_refused(Errc::parse_failed, 65);
  write(installed(3) / "manifest.json", manifest(package(4), R"("bin/run")"));
  expect_refused(Errc::parse_failed, 65);
}

TEST_F(EntrypointTest, RefusesAProgramThatIsNotAFileOfThePackage) {
  switch_to(3);
  const auto run = installed(3) / "bin/run";
  fs::remove(run);
  expect_refused(Errc::parse_failed, 65);
  fs::create_symlink("/bin/echo", run);
  expect_refused(Errc::parse_failed, 65);
  fs::remove(run);
  fs::create_directory(run);
  expect_refused(Errc::parse_failed, 65);
  fs::remove_all(run.parent_path());
  fs::create_directory_symlink("/bin", run.parent_path());
  expect_refused(Errc::parse_failed, 65);
}

TEST(RunCommandTest, EndsOnASignalThatTheCallerBlocks) {
  sigset_t blocked{};
  sigset_t previous{};
  ASSERT_EQ(sigemptyset(&blocked), 0);
  ASSERT_EQ(sigaddset(&blocked, SIGTERM), 0);
  ASSERT_EQ(::pthread_sigmask(SIG_BLOCK, &blocked, &previous), 0);
  const auto result = posix::run_command({"sh", "-c", "kill -TERM $$; exit 0"});
  ASSERT_EQ(::pthread_sigmask(SIG_SETMASK, &previous, nullptr), 0);
  ASSERT_FALSE(result);
  EXPECT_NE(result.error().message.find("signal 15"), std::string::npos) << result.error().message;
}

TEST_F(EntrypointTest, LauncherReportsUsageAndAProgramThatCannotRun) {
  auto started = posix::run_command({PHM_TEST_LAUNCHER});
  ASSERT_FALSE(started);
  EXPECT_NE(started.error().message.find("exit status 64"), std::string::npos);

  switch_to(3);
  write(installed(3) / "bin/run", "#!/nonexistent/interpreter\n");
  started = start();
  ASSERT_FALSE(started);
  EXPECT_NE(started.error().message.find("exit status 126"), std::string::npos)
      << started.error().message;
}

}  // namespace
}  // namespace phm::runtime::service
