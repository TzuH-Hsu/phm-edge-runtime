// SPDX-License-Identifier: Apache-2.0
#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <phm/runtime/update/command_source.hpp>
#include <phm/runtime/update/source_json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace phm::runtime::update {
namespace {

using namespace std::chrono_literals;

std::filesystem::path source_fixture(std::string_view filename) {
  return std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / "source" / filename;
}

class TempDir {
 public:
  TempDir() {
    auto pattern = (std::filesystem::temp_directory_path() / "runtime-source-XXXXXX").string();
    if (::mkdtemp(pattern.data()) == nullptr) {
      throw std::runtime_error("cannot create source test directory");
    }
    path_ = pattern;
  }
  ~TempDir() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

std::string read_file(const std::filesystem::path& path) {
  std::ifstream input{path, std::ios::binary};
  EXPECT_TRUE(input.is_open()) << path;
  return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

TEST(CommandSourceTest, SendsExactQueryAndReadsAnswer) {
  const TempDir tmp;
  const auto query_file = tmp.path() / "query output.json";
  const auto answer_file = source_fixture("answer_full.json");
  CommandSource source(
      {source_fixture("cat_answer.sh").string(), answer_file.string(), query_file.string()}, 5s);
  const TargetQuery query{.unacknowledged_results = {
                              {.id = 7,
                               .channel = "model",
                               .artifact_id = "art-0042",
                               .version = {.major = 2, .minor = 1, .patch = 0},
                               .code = ResultCode::applied,
                               .detail = std::nullopt,
                               .at = WallTime{1767225900000ms}},
                          }};

  const auto answer = source.query_targets(query);
  ASSERT_TRUE(answer) << answer.error().message;
  const auto expected = decode_target_answer(read_file(answer_file));
  ASSERT_TRUE(expected) << expected.error().message;
  EXPECT_EQ(answer.value(), expected.value());
  ASSERT_EQ(answer.value().timed_out_images.size(), 2U);
  EXPECT_EQ(answer.value().timed_out_images.front(),
            (FrozenVersion{.channel = "base",
                           .artifact_id = "art-0049",
                           .version = {.major = 4, .minor = 0, .patch = 0}}));
  EXPECT_EQ(read_file(query_file), read_file(source_fixture("query.json")));
}

TEST(CommandSourceTest, RecognizesIdentityDenialOnlyAfterSuccessfulExit) {
  const std::string reply = R"(cat >/dev/null; printf '%s\n' '{"error":"edge_not_active"}')";
  CommandSource denied({"/bin/sh", "-c", reply}, 5s);
  const auto answer = denied.query_targets({});
  ASSERT_FALSE(answer);
  EXPECT_EQ(answer.error().code, Errc::edge_not_active);

  CommandSource failed({"/bin/sh", "-c", reply + "; exit 3"}, 5s);
  const auto failed_answer = failed.query_targets({});
  ASSERT_FALSE(failed_answer);
  EXPECT_EQ(failed_answer.error().code, Errc::external_command_failed);
}

TEST(CommandSourceTest, ReturnsExitStatusAndSignal) {
  CommandSource bad_status({source_fixture("exit_3.sh").string()}, 5s);
  const auto exited = bad_status.query_targets({});
  ASSERT_FALSE(exited);
  EXPECT_EQ(exited.error().code, Errc::external_command_failed);
  EXPECT_NE(exited.error().message.find("status 3"), std::string::npos);

  CommandSource bad_signal({"/bin/sh", "-c", "kill -TERM $$"}, 5s);
  const auto signaled = bad_signal.query_targets({});
  ASSERT_FALSE(signaled);
  EXPECT_EQ(signaled.error().code, Errc::external_command_failed);
  EXPECT_NE(signaled.error().message.find("signal"), std::string::npos);
}

TEST(CommandSourceTest, TimesOutWhileWaitingForTheProcessGroup) {
  CommandSource source({source_fixture("sleep.sh").string()}, 1s);
  const auto before = std::chrono::steady_clock::now();
  const auto answer = source.query_targets({});
  const auto elapsed = std::chrono::steady_clock::now() - before;
  ASSERT_FALSE(answer);
  EXPECT_EQ(answer.error().code, Errc::external_command_failed);
  EXPECT_NE(answer.error().message.find("timed out after 1 s"), std::string::npos);
  EXPECT_GE(elapsed, 1s);
  EXPECT_LT(elapsed, 5s);
}

void expect_command_error(const Expected<TargetAnswer>& answer, std::string_view expected_error) {
  ASSERT_FALSE(answer);
  EXPECT_EQ(answer.error().code, Errc::external_command_failed);
  EXPECT_NE(answer.error().message.find(expected_error), std::string::npos)
      << answer.error().message;
}

void expect_descendant_stopped(std::string_view finish, std::string_view expected_error) {
  const TempDir tmp;
  const auto probe = tmp.path() / "descendant";
  ASSERT_EQ(::mkfifo(probe.c_str(), S_IRUSR | S_IWUSR), 0);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX open.
  const int reader = ::open(probe.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  ASSERT_GE(reader, 0);
  const std::string script = R"(exec 3>"$1"; printf x >&3; sleep 30 & )" + std::string(finish);
  CommandSource source({"/bin/sh", "-c", script, "source", probe.string()}, 1s);

  const auto answer = source.query_targets({});
  // The shell writes one byte, and the descendant inherits the writer.
  char started = 0;
  const auto bytes = ::read(reader, &started, 1);
  char discarded = 0;
  auto end_of_stream = ::read(reader, &discarded, 1);
  const auto deadline = std::chrono::steady_clock::now() + 1s;
  while (end_of_stream < 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(10ms);
    end_of_stream = ::read(reader, &discarded, 1);
  }
  static_cast<void>(::close(reader));

  expect_command_error(answer, expected_error);
  EXPECT_TRUE(bytes == 1 && started == 'x');
  EXPECT_EQ(end_of_stream, 0);
}

TEST(CommandSourceTest, KillsDescendantsOnTimeout) {
  expect_descendant_stopped("wait", "timed out");
}

TEST(CommandSourceTest, ReportsFailedExitWithStdoutHeldOpenAndKillsDescendants) {
  expect_descendant_stopped("exit 3", "status 3");
}

TEST(CommandSourceTest, ReportsMalformedOutputAndSpawnFailure) {
  CommandSource garbage({source_fixture("garbage.sh").string()}, 5s);
  const auto invalid = garbage.query_targets({});
  ASSERT_FALSE(invalid);
  EXPECT_EQ(invalid.error().code, Errc::parse_failed);

  const TempDir tmp;
  CommandSource missing({(tmp.path() / "missing").string()}, 5s);
  const auto failed = missing.query_targets({});
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code, Errc::external_command_failed);
  EXPECT_NE(failed.error().message.find("posix_spawn"), std::string::npos);
}

TEST(CommandSourceTest, EarlyExitBeforeReadingQueryAndWorkingDirectory) {
  CommandSource source(
      {"/bin/sh", "-c", "test \"$(pwd)\" = / || exit 4; printf '%s' '{\"targets\":[]}'"}, 5s);
  const TargetQuery query{.unacknowledged_results = {
                              {.channel = "model",
                               .artifact_id = std::string(kMaxAnswerBytes, 'x'),
                               .version = {},
                               .detail = std::nullopt},
                          }};
  const auto answer = source.query_targets(query);
  ASSERT_TRUE(answer) << answer.error().message;
  EXPECT_TRUE(answer.value().targets.empty());
}

TEST(CommandSourceTest, AllowsOutputAtTheLimitBeforeTheChildReadsInput) {
  const std::string json = R"({"targets":[]})";
  const auto padding = std::to_string(kMaxAnswerBytes - json.size());
  const std::string script =
      R"(head -c "$1" /dev/zero | tr '\000' ' '; printf '%s' "$2"; cat > /dev/null)";
  CommandSource source({"/bin/sh", "-c", script, "source", padding, json}, 5s);
  const TargetQuery query{.unacknowledged_results = {
                              {.channel = "model",
                               .artifact_id = std::string(kMaxAnswerBytes, 'x'),
                               .version = {},
                               .detail = std::nullopt},
                          }};

  const auto answer = source.query_targets(query);
  ASSERT_TRUE(answer) << answer.error().message;
  EXPECT_TRUE(answer.value().targets.empty());
}

TEST(CommandSourceTest, RejectsOutputOverTheByteLimit) {
  CommandSource source({"/usr/bin/head", "-c", std::to_string(kMaxAnswerBytes + 1), "/dev/zero"},
                       5s);
  const auto answer = source.query_targets({});
  ASSERT_FALSE(answer);
  EXPECT_EQ(answer.error().code, Errc::external_command_failed);
  EXPECT_NE(answer.error().message.find("output"), std::string::npos);
}

}  // namespace
}  // namespace phm::runtime::update
