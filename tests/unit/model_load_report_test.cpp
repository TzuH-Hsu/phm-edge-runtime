// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <fstream>
#include <iterator>
#include <optional>
#include <phm/runtime/health/probe_data.hpp>
#include <string>
#include <utility>
#include <vector>

namespace phm::runtime::health {
namespace {

using namespace std::chrono_literals;

constexpr WallTime kLoadedAt = std::chrono::sys_days{std::chrono::year{2026} / 1 / 1} + 20min + 5s;

Expected<ProbeData> parse_fixture(const std::string& name) {
  std::ifstream file{std::string{PHM_RUNTIME_FIXTURE_DIR} + "/probe/model_load_" + name + ".json"};
  const std::string text{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
  return parse_probe_data(text);
}

ModelLoadReport report(ModelLoadResult result, std::string text,
                       std::optional<std::string> reason) {
  return {.version = {.major = 2, .minor = 2, .patch = 0},
          .artifact_id = "art-0043",
          .result = result,
          .result_text = std::move(text),
          .reason = std::move(reason),
          .at = kLoadedAt};
}

TEST(ModelLoadReport, ReadsKnownAndUnknownValues) {
  const std::vector<std::pair<std::string, ModelLoadReport>> cases{
      {"unsupported", report(ModelLoadResult::unsupported, "unsupported", "operator_set")},
      {"ok", report(ModelLoadResult::ok, "ok", std::nullopt)},
      {"unknown_values",
       report(ModelLoadResult::unsupported, "unsupported", "quantisation_scheme")},
      {"unknown_result", report(ModelLoadResult::other, "deferred", std::nullopt)},
  };
  for (const auto& [name, expected] : cases) {
    SCOPED_TRACE(name);
    const auto probe = parse_fixture(name);
    ASSERT_TRUE(probe) << probe.error().message;
    EXPECT_EQ(probe.value().model_load, expected);
  }
}

TEST(ModelLoadReport, AMissingReportOrArtifactIsAccepted) {
  for (const auto* const text :
       {R"({"format_version":1})", R"({"format_version":1,"model_load":null})"}) {
    const auto probe = parse_probe_data(text);
    ASSERT_TRUE(probe);
    EXPECT_FALSE(probe.value().model_load);
  }
  const auto older = parse_probe_data(
      R"({"format_version":1,"model_load":{"version":"2.2.0","result":"ok","at":"2026-01-01T00:20:05.000Z"}})");
  ASSERT_TRUE(older) << older.error().message;
  auto expected = report(ModelLoadResult::ok, "ok", std::nullopt);
  expected.artifact_id.reset();
  EXPECT_EQ(older.value().model_load, expected);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(ModelLoadReport, NamesTheInvalidMember) {
  const auto bad_version = parse_fixture("bad_version");
  ASSERT_FALSE(bad_version);
  EXPECT_EQ(bad_version.error().code, Errc::parse_failed);
  EXPECT_NE(bad_version.error().message.find("model_load.version"), std::string::npos);

  constexpr std::array<std::pair<const char*, const char*>, 6> kCases{{
      {"model_load.at", R"({"version":"2.2.0","result":"ok"})"},
      {"model_load.result", R"({"version":"2.2.0","at":"2026-01-01T00:20:05.000Z"})"},
      {"model_load.version", R"({"result":"ok","at":"2026-01-01T00:20:05.000Z"})"},
      {"model_load.reason",
       R"({"version":"2.2.0","result":"ok","reason":1,"at":"2026-01-01T00:20:05.000Z"})"},
      {"model_load.artifact_id",
       R"({"version":"2.2.0","result":"ok","artifact_id":"","at":"2026-01-01T00:20:05.000Z"})"},
      {"model_load", R"("ok")"},
  }};
  for (const auto& [name, member] : kCases) {
    const auto probe =
        parse_probe_data(std::string{R"({"format_version":1,"model_load":)"} + member + "}");
    ASSERT_FALSE(probe) << name;
    EXPECT_EQ(probe.error().code, Errc::parse_failed);
    EXPECT_EQ(probe.error().message, std::string{"invalid probe member "} + name);
  }
}

}  // namespace
}  // namespace phm::runtime::health
