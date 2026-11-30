// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <phm/runtime/health/probe_file.hpp>
#include <string>
#include <string_view>

namespace phm::runtime::health {
namespace {

using namespace std::chrono_literals;

TEST(ProbeData, ReadsKnownMembersFromCurrentAndNewerFormats) {
  const auto base = ProbeFile{PHM_RUNTIME_FIXTURE_DIR "/probe/healthy.json"}.read_probe();
  ASSERT_TRUE(base) << base.error().message;
  EXPECT_EQ(base.value().format_version, 1);
  EXPECT_EQ(base.value().written_at, parse_wall_time("2026-01-01T00:10:00.000Z"));
  EXPECT_TRUE(base.value().clock_synced);
  EXPECT_TRUE(base.value().sampling_active);
  EXPECT_EQ(base.value().sampling_started, true);
  EXPECT_EQ(base.value().sampling_stopped, false);
  EXPECT_EQ(base.value().running.application_version, Version::parse("1.4.0"));
  EXPECT_EQ(base.value().running.model_version, Version::parse("2.1.0"));
  EXPECT_EQ(base.value().running.model_artifact_id, "model-example");
  const ModelTiming expected_model{.window = 10.5s, .stride = 2.5s, .output_range = OutputRange{}};
  EXPECT_EQ(base.value().model, expected_model);
  EXPECT_EQ(base.value().last_reading_at, parse_wall_time("2026-01-01T00:09:59.500Z"));
  EXPECT_EQ(base.value().recent_outputs, (std::vector<InferenceOutput>{{0.12, 0.4}, {0.1, 0.38}}));
  EXPECT_EQ(base.value().last_queue_write_result, QueueWriteResult::ok);
  EXPECT_EQ(base.value().queue_write_failures_total, 0U);
  EXPECT_EQ(base.value().consecutive_zero_outputs, 0U);

  const auto future = ProbeFile{PHM_RUNTIME_FIXTURE_DIR "/probe/newer_format.json"}.read_probe();
  ASSERT_TRUE(future) << future.error().message;
  auto expected = base.value();
  expected.format_version = 2;
  EXPECT_EQ(future.value(), expected);
}

TEST(ProbeData, DefaultsMissingAndNullFields) {
  const auto minimal = parse_probe_data(R"({"format_version": 1})");
  ASSERT_TRUE(minimal);
  EXPECT_EQ(minimal.value(), ProbeData{});

  const auto nullable = parse_probe_data(R"({"format_version": 1, "written_at": null,
    "clock_synced": null, "sampling_active": null, "sampling_started": null,
    "sampling_stopped": null, "inference_suspended": null, "running": null, "model": null,
    "inference_skip": null, "recent_outputs": null, "consecutive_zero_outputs": null,
    "last_queue_write_result": null, "queue_write_failures_total": null,
    "last_queue_write_failure_at": null, "last_binding_switch_at": null})");
  ASSERT_TRUE(nullable);
  EXPECT_EQ(nullable.value(), ProbeData{});
}

TEST(ProbeData, ReportsMalformedFieldsAndUnsupportedVersion) {
  const auto wrong_type = ProbeFile{PHM_RUNTIME_FIXTURE_DIR "/probe/malformed.json"}.read_probe();
  ASSERT_FALSE(wrong_type);
  EXPECT_EQ(wrong_type.error().code, Errc::parse_failed);
  EXPECT_NE(wrong_type.error().message.find("clock_synced"), std::string::npos);
  for (const auto version : {0, -1}) {
    const auto result = parse_probe_data("{\"format_version\":" + std::to_string(version) + "}");
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::unsupported_format);
  }
}

// GoogleTest assertion expansions inside the loop inflate this metric.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(ProbeData, RejectsMalformedObjects) {
  constexpr std::array kInvalid{
      "[",
      "[]",
      "{}",
      R"({"format_version": null})",
      R"({"format_version": "1"})",
      R"({"format_version": 1.0})",
      R"({"format_version": 9223372036854775808})",
      R"({"format_version":1,"recent_outputs":[[]]})",
      R"({"format_version":1,"recent_outputs":[["0.1"]]})",
      R"({"format_version":1,"last_reading_at":"2026-01-01T00:09:59Z"})",
      R"({"format_version":1,"last_reading_at":123})",
      R"({"format_version":1,"last_reading_at":"2026-02-29T00:09:59.000Z"})",
      R"({"format_version":1,"running":{"model_version":"1.2"}})",
      R"({"format_version":1,"running":{"model_artifact_id":""}})",
      R"({"format_version":1,"model":{"window_s":0.5}})",
      R"({"format_version":1,"model":{"window_s":0,"stride_s":2}})",
      R"({"format_version":1,"model":{"window_s":1,"stride_s":2,"output_range":{"min":0}}})",
      R"({"format_version":1,"model":{"window_s":1,"stride_s":2,"output_range":{"min":1,"max":1}}})",
      R"({"format_version":1,"consecutive_zero_outputs":-1})",
  };
  for (const auto* input : kInvalid) {
    SCOPED_TRACE(input);
    const auto result = parse_probe_data(input);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::parse_failed);
  }
}

TEST(ProbeData, RejectsOversizeInputAndEmbeddedNullBytes) {
  const auto oversize = parse_probe_data(std::string(kMaxProbeFileBytes + 1, ' '));
  ASSERT_FALSE(oversize);
  EXPECT_EQ(oversize.error().code, Errc::parse_failed);

  using namespace std::string_view_literals;
  const auto with_null = parse_probe_data("{\"format_version\":1}\0false"sv);
  ASSERT_FALSE(with_null);
  EXPECT_EQ(with_null.error().code, Errc::parse_failed);
}

TEST(ProbeData, ReadsSkipEvidenceWithoutRequiringLegacyBoolean) {
  const auto result = parse_probe_data(R"({"format_version":1,"inference_skip":{
      "reason":"skip_inference","quality":"timeout","at":"2026-01-01T00:09:55.000Z",
      "future_member":[null]}})");
  ASSERT_TRUE(result);
  EXPECT_FALSE(result.value().inference_suspended);
  const auto at = parse_wall_time("2026-01-01T00:09:55.000Z");
  const InferenceSkip expected{.quality = SensorQuality::timeout, .at = at.value_or(WallTime{})};
  EXPECT_EQ(result.value().inference_skip, expected);
  EXPECT_FALSE(result.value().malformed_inference_skip);
}

// GoogleTest assertion expansions inside the loop inflate this metric.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(ProbeData, PreservesIndependentEvidenceWhenSkipIsMalformed) {
  constexpr std::array kMalformedSkips{
      "false", "{}", R"({"reason":"other","quality":"timeout","at":"2026-01-01T00:09:55.000Z"})",
      R"({"reason":"skip_inference","quality":"good","at":"2026-01-01T00:09:55.000Z"})",
      R"({"reason":"skip_inference","quality":"crc_error","at":"invalid"})"};
  for (const auto* malformed : kMalformedSkips) {
    SCOPED_TRACE(malformed);
    const auto result = parse_probe_data(
        std::string{R"({"format_version":1,"sampling_active":true,"inference_skip":)"} + malformed +
        "}");
    ASSERT_TRUE(result);
    EXPECT_TRUE(result.value().sampling_active);
    EXPECT_TRUE(result.value().malformed_inference_skip);
    EXPECT_FALSE(result.value().inference_skip);
  }
}

// GoogleTest assertion expansions inside the loop inflate this metric.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(ProbeData, PreservesIndependentEvidenceWhenQueueObservationIsMalformed) {
  constexpr std::array kMalformedQueueEvidence{
      R"("queue_write_failures_total":-1)",
      R"("queue_write_failures_total":1.0)",
      R"("queue_write_failures_total":"1")",
      R"("queue_write_failures_total":18446744073709551616)",
      R"("last_queue_write_result":"unknown","queue_write_failures_total":10)",
      R"("last_queue_write_failure_at":"invalid","queue_write_failures_total":10)"};
  for (const auto* malformed : kMalformedQueueEvidence) {
    SCOPED_TRACE(malformed);
    const auto result = parse_probe_data(
        std::string{R"({"format_version":1,"sampling_active":true,)"} + malformed + "}");
    ASSERT_TRUE(result);
    EXPECT_TRUE(result.value().sampling_active);
    EXPECT_TRUE(result.value().malformed_queue_evidence);
  }
}

TEST(ProbeData, AcceptsFullUnsignedQueueCountAndCapacityRefusal) {
  const auto result = parse_probe_data(R"({"format_version":1,"recent_outputs":[[4,null]],
      "queue_write_failures_total":18446744073709551615,"last_queue_write_result":"full"})");
  ASSERT_TRUE(result);
  EXPECT_FALSE(result.value().malformed_queue_evidence);
  EXPECT_EQ(result.value().last_queue_write_result, QueueWriteResult::full);
  EXPECT_EQ(result.value().queue_write_failures_total, std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(result.value().recent_outputs, (std::vector<InferenceOutput>{{4, std::nullopt}}));
}

}  // namespace
}  // namespace phm::runtime::health
