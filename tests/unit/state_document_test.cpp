// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <phm/runtime/state/state_document.hpp>
#include <string>
#include <string_view>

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

}  // namespace
}  // namespace phm::runtime::state
