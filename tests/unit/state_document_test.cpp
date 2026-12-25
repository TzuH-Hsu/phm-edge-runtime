// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <phm/runtime/state/resume.hpp>
#include <phm/runtime/state/state_document.hpp>
#include <string>
#include <string_view>
#include <utility>

namespace phm::runtime::state {
namespace {

std::string fixture(std::string_view name) {
  const std::ifstream file(std::string(PHM_RUNTIME_FIXTURE_DIR) + "/state/" + std::string(name));
  EXPECT_TRUE(file.is_open()) << name;
  return {std::istreambuf_iterator<char>{file.rdbuf()}, std::istreambuf_iterator<char>{}};
}

TEST(StateDocument, RoundTripsFullDocumentInFieldOrder) {
  const auto decoded = decode_state_document(fixture("state_v1.json"));
  ASSERT_TRUE(decoded) << decoded.error().message;
  const auto& document = decoded.value();
  EXPECT_EQ(document.revision, 41U);
  EXPECT_EQ(document.channels.at("model").state, ChannelState::trial);
  EXPECT_EQ(document.channels.at("model").current, Version::parse("2.1.0"));
  EXPECT_EQ(document.channels.at("model").applied_at, parse_wall_time("2026-01-01T00:05:00.000Z"));
  ASSERT_EQ(document.unacknowledged_results.size(), 1U);
  EXPECT_EQ(document.unacknowledged_results.front().code, ResultCode::applied);
  ASSERT_EQ(document.blocklist.size(), 1U);
  EXPECT_EQ(document.blocklist.front().code, "rolled_back_health");
  EXPECT_EQ(document.health.healthy, true);

  const auto encoded = encode_state_document(document);
  EXPECT_TRUE(encoded.starts_with("{\n  \"format_version\": 1,\n  \"revision\": 41,\n"));
  EXPECT_TRUE(encoded.ends_with("}\n"));
  EXPECT_LT(encoded.find("\"current\""), encoded.find("\"safe\""));
  EXPECT_LT(encoded.find("\"awaiting_boot_slot\""), encoded.find("\"switching_revision\""));
  EXPECT_EQ(encoded.find("\"awaiting_boot_slot\""), encoded.rfind("\"awaiting_boot_slot\""));
  const auto reloaded = decode_state_document(encoded);
  ASSERT_TRUE(reloaded) << reloaded.error().message;
  EXPECT_EQ(reloaded.value(), document);
}

TEST(StateDocument, KeepsNewerFormatAndUnknownMembers) {
  const auto decoded = decode_state_document(fixture("state_future.json"));
  ASSERT_TRUE(decoded) << decoded.error().message;
  const auto& document = decoded.value();
  EXPECT_EQ(document.format_version, 3);
  EXPECT_EQ(document.revision, 41U);
  EXPECT_EQ(document.channels.at("model").current, Version::parse("2.1.0"));
  EXPECT_EQ(document.unknown.at("maintenance_window"), R"({"start":"02:00"})");
  EXPECT_EQ(document.channels.at("model").unknown.at("quantization"), R"("int8")");
  const auto encoded = encode_state_document(document);
  EXPECT_LT(encoded.find("\"last_all_safe\""), encoded.find("\"maintenance_window\""));
  const auto reloaded = decode_state_document(encoded);
  ASSERT_TRUE(reloaded) << reloaded.error().message;
  EXPECT_EQ(reloaded.value(), document);
}

TEST(StateDocument, DefaultsAllAbsentOptionalFields) {
  const auto decoded = decode_state_document(fixture("state_minimal.json"));
  ASSERT_TRUE(decoded) << decoded.error().message;
  StateDocument expected;
  expected.revision = 3;
  ChannelRecord app;
  app.kind = ChannelKind::application;
  app.current = Version::parse("1.3.0");
  expected.channels.emplace("app", app);
  EXPECT_EQ(decoded.value(), expected);
}

TEST(StateDocument, KnownHealthFieldsTakePrecedence) {
  StateDocument document;
  document.health.healthy = true;
  document.health.unmet = {"queue_writes"};
  document.health.recovery_attempts = 2;
  document.health.last_observed_queue_write_failures_total = 0;
  const auto expected = document;
  document.health.unknown = {{"healthy", "false"},
                             {"recovery_attempts", "9"},
                             {"unmet", "[]"},
                             {"last_observed_queue_write_failures_total", "7"}};

  const auto decoded = decode_state_document(encode_state_document(document));
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded.value(), expected);
}

TEST(StateDocument, QueueWriteFailureBaselineCanBeAbsentOrNull) {
  for (const auto* input : {
           R"({"format_version":1,"revision":1,"channels":{},"health":{}})",
           R"({"format_version":1,"revision":1,"channels":{},"health":{
                 "last_observed_queue_write_failures_total":null}})",
       }) {
    SCOPED_TRACE(input);
    const auto decoded = decode_state_document(input);
    ASSERT_TRUE(decoded) << decoded.error().message;
    EXPECT_EQ(decoded.value().health.last_observed_queue_write_failures_total, std::nullopt);
    EXPECT_TRUE(decoded.value().health.unknown.empty());
  }
}

TEST(StateDocument, RejectsMalformedQueueWriteFailureBaseline) {
  for (const auto* total : {"-1", "1.0", "18446744073709551616", R"("1")", "true"}) {
    SCOPED_TRACE(total);
    const auto decoded = decode_state_document(
        std::string{R"({"format_version":1,"revision":1,"channels":{},"health":{
                         "last_observed_queue_write_failures_total":)"} +
        total + "}}");
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
}

TEST(StateDocument, RoundTripsAbsentCompleteAndPartialImageMarkers) {
  const auto decoded = decode_state_document(R"({
    "format_version":1,"revision":1,"channels":{
      "none":{"kind":"image","state":"switching","awaiting_boot_slot":null,
              "awaiting_boot_id":null,"awaiting_marked_at":null},
      "complete":{"kind":"image","state":"switching","awaiting_boot_slot":"rootfs.1",
                  "awaiting_boot_id":"boot-example","awaiting_marked_at":"2026-01-01T00:03:00.000Z"},
      "slot_only":{"kind":"image","state":"switching","awaiting_boot_slot":"rootfs.1"},
      "id_only":{"kind":"image","state":"switching","awaiting_boot_id":"boot-example"},
      "time_only":{"kind":"image","state":"switching","awaiting_marked_at":"2026-01-01T00:03:00.000Z"}
    }})");
  ASSERT_TRUE(decoded) << decoded.error().message;
  const auto& channels = decoded.value().channels;
  const auto time = parse_wall_time("2026-01-01T00:03:00.000Z");
  const auto& no_marker = channels.at("none");
  EXPECT_FALSE(no_marker.awaiting_boot_slot);
  EXPECT_FALSE(no_marker.awaiting_boot_id);
  EXPECT_FALSE(no_marker.awaiting_marked_at);
  const auto& complete = channels.at("complete");
  EXPECT_EQ(complete.awaiting_boot_slot, "rootfs.1");
  EXPECT_EQ(complete.awaiting_boot_id, "boot-example");
  EXPECT_EQ(complete.awaiting_marked_at, time);
  EXPECT_EQ(channels.at("slot_only").awaiting_boot_slot, "rootfs.1");
  EXPECT_FALSE(channels.at("slot_only").awaiting_boot_id);
  EXPECT_EQ(channels.at("id_only").awaiting_boot_id, "boot-example");
  EXPECT_FALSE(channels.at("id_only").awaiting_boot_slot);
  EXPECT_EQ(channels.at("time_only").awaiting_marked_at, time);
  EXPECT_FALSE(channels.at("time_only").awaiting_boot_slot);

  const auto reloaded = decode_state_document(encode_state_document(decoded.value()));
  ASSERT_TRUE(reloaded) << reloaded.error().message;
  EXPECT_EQ(reloaded.value(), decoded.value());
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(StateDocument, RoundTripsImageTrialAndRollbackThroughResume) {
  const auto decoded = decode_state_document(fixture("state_image_trial.json"));
  ASSERT_TRUE(decoded) << decoded.error().message;
  const auto& image = decoded.value().channels.at("image");
  if (!image.image_attempt || !image.image_rollback_intent) {
    FAIL() << "expected an image attempt and rollback intent";
  }
  const auto& attempt = *image.image_attempt;
  EXPECT_EQ(attempt.artifact_id, "artifact-trial");
  EXPECT_EQ(attempt.version, Version::parse("4.1.0").value_or(Version{}));
  EXPECT_EQ(attempt.switching_revision, 50U);
  EXPECT_EQ(attempt.original_slot, "rootfs.0");
  EXPECT_EQ(attempt.target_slot, "rootfs.1");
  EXPECT_TRUE(attempt.activation_evidence);
  ASSERT_EQ(attempt.trial_boots.size(), 2U);
  EXPECT_EQ(attempt.trial_boots.back().last_revision, 58U);
  ASSERT_TRUE(attempt.first_switching_send);
  ASSERT_TRUE(attempt.first_new_slot_heartbeat_ack);
  EXPECT_FALSE(attempt.first_new_slot_heartbeat_ack.value_or(ImageTrialAck{}).clock_synced_at_ack);
  EXPECT_TRUE(attempt.first_synced_observation);
  EXPECT_TRUE(attempt.timed_out_mark_pending);
  EXPECT_EQ(attempt.unknown.at("future_attempt_member"), R"({"counter":3})");
  const auto& intent = *image.image_rollback_intent;
  EXPECT_EQ(intent.code, ResultCode::rolled_back);
  EXPECT_EQ(intent.detail, "frozen");
  EXPECT_FALSE(intent.safe_artifact_id);
  EXPECT_EQ(plan_resume(image), ResumeAction::continue_trial);
  EXPECT_EQ(record_after_resume(image, plan_resume(image)), image);

  const auto reloaded = decode_state_document(encode_state_document(decoded.value()));
  ASSERT_TRUE(reloaded) << reloaded.error().message;
  EXPECT_EQ(reloaded.value(), decoded.value());
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(StateDocument, LegacyTimingAndExplicitNullHaveNoImageAttemptOrIntent) {
  for (const auto* additions : {"", R"(,"image_attempt":null,"image_rollback_intent":null)"}) {
    const auto decoded =
        decode_state_document(std::string{R"({"format_version":1,"revision":50,"channels":{"image":{
          "kind":"image","state":"switching","switching_revision":50,
          "timed_out_mark_pending":true,"awaiting_boot_id":"legacy-boot")"} +
                              additions + "}}}");
    ASSERT_TRUE(decoded) << decoded.error().message;
    const auto& image = decoded.value().channels.at("image");
    EXPECT_TRUE(image.timed_out_mark_pending);
    EXPECT_FALSE(image.image_attempt);
    EXPECT_FALSE(image.image_rollback_intent);
    EXPECT_EQ(plan_resume(image), ResumeAction::resolve_image_boot);
    EXPECT_EQ(record_after_resume(image, plan_resume(image)), image);
    const auto reloaded = decode_state_document(encode_state_document(decoded.value()));
    ASSERT_TRUE(reloaded) << reloaded.error().message;
    EXPECT_EQ(reloaded.value(), decoded.value());
  }
}

TEST(StateDocument, RejectsInvalidImageRecords) {
  constexpr std::array replacements{
      std::pair{R"("switching_revision": 50)", R"("switching_revision": 0)"},
      std::pair{R"("artifact_id": "artifact-trial")", R"("artifact_id": "")"},
      std::pair{R"("source_os_boot_id": "11111111-1111-4111-8111-111111111111")",
                R"("source_os_boot_id": "invalid")"},
      std::pair{R"("revision": 51)", R"("revision": 52)"},
      std::pair{R"("revision": 54)", R"("revision": 55)"},
      std::pair{R"("last_revision": 58)", R"("last_revision": 59)"},
      std::pair{R"("safe_slot": "rootfs.0")", R"("safe_slot": "rootfs.1")"},
      std::pair{R"("code": "rolled_back")", R"("code": "applied")"},
      std::pair{R"("detail": "frozen")", R"("detail": null)"},
  };
  for (const auto& [original, replacement] : replacements) {
    auto data = fixture("state_image_trial.json");
    const auto index = data.find(original);
    ASSERT_NE(index, std::string::npos);
    data.replace(index, std::string_view{original}.size(), replacement);
    SCOPED_TRACE(replacement);
    const auto decoded = decode_state_document(data);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(StateDocument, RejectsSyncObservationFromABootBeforeTheAck) {
  const auto decoded = decode_state_document(fixture("state_image_trial.json"));
  ASSERT_TRUE(decoded);
  auto document = decoded.value();
  auto& image_attempt = document.channels.at("image").image_attempt;
  if (!image_attempt || !image_attempt->first_synced_observation ||
      !image_attempt->first_new_slot_heartbeat_ack || image_attempt->trial_boots.size() != 2U) {
    FAIL() << "expected two boot ranges and the ACK and sync observation";
  }
  auto& attempt = *image_attempt;
  attempt.first_synced_observation->os_boot_id = attempt.trial_boots.front().os_boot_id;
  attempt.first_new_slot_heartbeat_ack->os_boot_id = attempt.trial_boots.back().os_boot_id;
  attempt.first_new_slot_heartbeat_ack->revision = attempt.trial_boots.back().first_revision;
  const auto rejected = decode_state_document(encode_state_document(document));
  ASSERT_FALSE(rejected);
  EXPECT_EQ(rejected.error().code, Errc::parse_failed);
}

TEST(StateDocument, RejectsInvalidFormatVersions) {
  constexpr std::array invalid{
      R"({"revision":1,"channels":{}})",
      R"({"format_version":0,"revision":1,"channels":{}})",
      R"({"format_version":-1,"revision":1,"channels":{}})",
      R"({"format_version":"1","revision":1,"channels":{}})",
      R"({"format_version":1.0,"revision":1,"channels":{}})",
      R"({"format_version":9223372036854775808,"revision":1,"channels":{}})",
  };
  for (const auto* input : invalid) {
    SCOPED_TRACE(input);
    const auto decoded = decode_state_document(input);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::unsupported_format);
  }
}

TEST(StateDocument, RejectsInvalidStateAndFieldValues) {
  constexpr std::array invalid{
      "not json",
      "[]",
      R"({"format_version":1,"revision":3})",
      R"({"format_version":1,"channels":{}})",
      R"({"format_version":1,"revision":-1,"channels":{}})",
      R"({"format_version":1,"revision":1.0,"channels":{}})",
      R"({"format_version":1,"revision":18446744073709551616,"channels":{}})",
      R"({"format_version":1,"revision":1,"channels":{},"next_result_id":0})",
      R"({"format_version":1,"revision":1,"channels":{},"health":{"unmet":[42]}})",
      R"({"format_version":1,"revision":1,"channels":{},"unacknowledged_results":[{}]})",
      R"({"format_version":1,"revision":1,"channels":{},"blocklist":null})",
      R"({"format_version":1,"revision":1,"channels":{"app":{"kind":"application"}}})",
      R"({"format_version":1,"revision":1,"channels":{"app":{"kind":"unknown","state":"confirmed"}}})",
      R"({"format_version":1,"revision":1,"channels":{"app":{"kind":"application","state":"paused"}}})",
      R"({"format_version":1,"revision":1,"channels":{"app":{"kind":"application","state":"confirmed","current":"1.3"}}})",
      R"({"format_version":1,"revision":1,"channels":{"app":{"kind":"application","state":"trial","failure_count":4294967296}}})",
  };
  for (const auto* input : invalid) {
    SCOPED_TRACE(input);
    const auto decoded = decode_state_document(input);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
}

TEST(StateDocument, RejectsInvalidImageMarkers) {
  constexpr std::array members{R"("awaiting_boot_slot":3)", R"("awaiting_boot_id":[])",
                               R"("awaiting_marked_at":false)",
                               R"("awaiting_marked_at":"bad time")"};
  for (const auto* member : members) {
    SCOPED_TRACE(member);
    const auto decoded = decode_state_document(
        std::string{
            R"({"format_version":1,"revision":1,"channels":{"image":{"kind":"image","state":"switching",)"} +
        member + "}}}");
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
}

TEST(StateDocument, PreservesMaximumUnsignedRevision) {
  const auto decoded = decode_state_document(
      R"({"format_version":1,"revision":18446744073709551615,"channels":{}})");
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded.value().revision, std::numeric_limits<std::uint64_t>::max());
  EXPECT_NE(encode_state_document(decoded.value()).find("18446744073709551615"), std::string::npos);
}

TEST(ShippedVersions, ReadsVersionsAndExplicitEmptyChannels) {
  const auto decoded = decode_shipped_versions(fixture("shipped_versions.json"));
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded.value().channels.at("image"), Version::parse("4.0.0"));
  EXPECT_EQ(decoded.value().channels.at("app"), Version::parse("1.3.0"));
  EXPECT_EQ(decoded.value().channels.at("model"), std::nullopt);
}

TEST(ShippedVersions, RejectsInvalidShapeAndFormat) {
  const auto missing = decode_shipped_versions(R"({"channels":{}})");
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, Errc::unsupported_format);

  for (const auto* input : {R"({"format_version":1})", R"({"format_version":1,"channels":[]})",
                            R"({"format_version":1,"channels":{"app":"1.3"}})"}) {
    SCOPED_TRACE(input);
    const auto decoded = decode_shipped_versions(input);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(StateDocument, DirectoryPackageMembersAreOptionalAndRoundTrip) {
  const auto older = decode_state_document(
      R"({"format_version":1,"revision":3,"channels":{"app":{"kind":"application","state":"trial","current":"1.4.0"}}})");
  ASSERT_TRUE(older) << older.error().message;
  const auto& plain = older.value().channels.at("app");
  EXPECT_FALSE(plain.current_name);
  EXPECT_FALSE(plain.pending_rollback);
  EXPECT_FALSE(plain.restart_pending);
  EXPECT_FALSE(plain.start_refused);
  EXPECT_TRUE(older.value().last_all_safe_names.empty());

  auto document = older.value();
  auto& record = document.channels.at("app");
  record.current_name = "example-app";
  record.safe_name = "example-app";
  record.target_name = "other-app";
  record.pending_rollback = DirectoryRollback{.name = "example-app",
                                              .version = {.major = 1, .minor = 3, .patch = 0},
                                              .code = ResultCode::rolled_back_health,
                                              .unknown = {}};
  record.package_artifact_ids = {{"example-app-1.4.0", "art-0034"}};
  record.restart_pending = true;
  record.start_refused = ResultCode::rejected_incompatible;
  document.last_all_safe_names = {{"app", "example-app"}};
  const auto reloaded = decode_state_document(encode_state_document(document));
  ASSERT_TRUE(reloaded) << reloaded.error().message;
  EXPECT_EQ(reloaded.value(), document);
}

TEST(StateDocument, RefusesInvalidDirectoryPackageMembers) {
  for (const std::string member :
       {R"("current_name":"../app")", R"("safe_name":"")", R"("target_name":7)",
        R"("pending_rollback":{"name":"a/b","version":"1.0.0","code":"rolled_back_health"})",
        R"("pending_rollback":{"name":"example-app","version":"1.0.0","code":"applied"})"}) {
    const auto decoded = decode_state_document(
        R"({"format_version":1,"revision":3,"channels":{"app":{"kind":"application","state":"trial",)" +
        member + "}}}");
    ASSERT_FALSE(decoded) << member;
    EXPECT_EQ(decoded.error().code, Errc::parse_failed) << member;
  }
}

}  // namespace
}  // namespace phm::runtime::state
