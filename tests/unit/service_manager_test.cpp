// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/service/service_manager.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

namespace phm::runtime::service {
namespace {

namespace fs = std::filesystem;

// The script reads its answer from the environment of the test process.
// NOLINTBEGIN(concurrency-mt-unsafe) - these tests have one thread.
class ServiceManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (fs::temp_directory_path() / "service-manager-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    ASSERT_EQ(::setenv("FAKE_LOG", (directory_ / "log").c_str(), 1), 0);
    answer("");
  }

  void TearDown() override {
    for (const auto* name : {"FAKE_LOG", "FAKE_STDOUT", "FAKE_STDERR", "FAKE_EXIT"}) {
      EXPECT_EQ(::unsetenv(name), 0);
    }
    std::error_code error;
    fs::remove_all(directory_, error);
    EXPECT_FALSE(error);
  }

  static void answer(const std::string& standard_output, const std::string& standard_error = "",
                     const std::string& exit_status = "0") {
    ASSERT_EQ(::setenv("FAKE_STDOUT", standard_output.c_str(), 1), 0);
    ASSERT_EQ(::setenv("FAKE_STDERR", standard_error.c_str(), 1), 0);
    ASSERT_EQ(::setenv("FAKE_EXIT", exit_status.c_str(), 1), 0);
  }

  [[nodiscard]] std::string log() const {
    std::ifstream file{directory_ / "log"};
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
  }

  [[nodiscard]] SystemctlServiceManager& manager() { return manager_; }

 private:
  fs::path directory_;
  SystemctlServiceManager manager_{fs::path{PHM_RUNTIME_FIXTURE_DIR} /
                                   "service/fake-systemctl.sh"};
};
// NOLINTEND(concurrency-mt-unsafe)

template <typename T>
void expect_error(const Expected<T>& result, Errc code) {
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, code) << result.error().message;
}

TEST_F(ServiceManagerTest, RunsOneSystemctlCommandPerCall) {
  EXPECT_TRUE(manager().start("app.service"));
  EXPECT_TRUE(manager().stop("app.service"));
  EXPECT_TRUE(manager().restart("app.service"));
  EXPECT_TRUE(manager().send_signal("app.service", "SIGHUP"));
  EXPECT_EQ(log(),
            "start app.service\nstop app.service\nrestart app.service\n"
            "kill --kill-whom=main --signal=SIGHUP app.service\n");
}

TEST_F(ServiceManagerTest, ReadsTheStatusInAnyOrder) {
  answer("ActiveState=active\nNRestarts=2\n", "a warning\n");
  auto status = manager().status("app.service");
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_EQ(status.value(), (ServiceStatus{.active_state = ActiveState::active, .n_restarts = 2}));
  EXPECT_EQ(log(), "show --property=ActiveState --property=NRestarts app.service\n");

  answer("NRestarts=0\nActiveState=inactive");
  status = manager().status("app.service");
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_EQ(status.value(), ServiceStatus{});
}

TEST_F(ServiceManagerTest, RefusesAStatusItCannotRead) {
  for (const auto* output :
       {"", "ActiveState=active\n", "NRestarts=1\n", "ActiveState=sleeping\nNRestarts=1\n",
        "ActiveState=active\nNRestarts=\n", "ActiveState=active\nNRestarts=1x\n",
        "ActiveState=active\nNRestarts=-1\n", "ActiveState=active\nNRestarts=4294967296\n",
        "ActiveStateX=active\nNRestarts=1\n"}) {
    SCOPED_TRACE(output);
    answer(output);
    expect_error(manager().status("app.service"), Errc::parse_failed);
  }
}

TEST_F(ServiceManagerTest, RefusesNamesBeforeItRunsAnything) {
  for (const auto* unit : {"-app.service", "app service", "app.socket", "app/x.service", ""}) {
    SCOPED_TRACE(unit);
    expect_error(manager().start(unit), Errc::invalid_argument);
    expect_error(manager().stop(unit), Errc::invalid_argument);
    expect_error(manager().restart(unit), Errc::invalid_argument);
    expect_error(manager().send_signal(unit, "SIGHUP"), Errc::invalid_argument);
    expect_error(manager().status(unit), Errc::invalid_argument);
  }
  for (const auto* signal : {"HUP", "SIGKILL", "1", ""}) {
    SCOPED_TRACE(signal);
    expect_error(manager().send_signal("app.service", signal), Errc::invalid_argument);
  }
  EXPECT_EQ(log(), "");
}

TEST_F(ServiceManagerTest, ReportsTheExitStatusAndTheFirstErrorLine) {
  answer("", "Unit app.service not found.\\nSee the log.\\n", "5");
  const auto result = manager().restart("app.service");
  expect_error(result, Errc::external_command_failed);
  EXPECT_NE(result.error().message.find("restart app.service: exit status 5: "
                                        "Unit app.service not found."),
            std::string::npos)
      << result.error().message;
  EXPECT_EQ(result.error().message.find("See the log"), std::string::npos);
}

TEST_F(ServiceManagerTest, ReportsAMissingProgram) {
  expect_error(SystemctlServiceManager{"/nonexistent/systemctl"}.start("app.service"),
               Errc::external_command_failed);
  expect_error(SystemctlServiceManager{"no-such-systemctl"}.start("app.service"),
               Errc::external_command_failed);
}

}  // namespace
}  // namespace phm::runtime::service
