// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <phm/runtime/update/source_json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace phm::runtime::update {
namespace {

std::string source_fixture(std::string_view name) {
  const std::ifstream file(std::string(PHM_RUNTIME_FIXTURE_DIR) + "/source/" + std::string(name));
  EXPECT_TRUE(file.is_open()) << name;
  return {std::istreambuf_iterator<char>{file.rdbuf()}, std::istreambuf_iterator<char>{}};
}

TEST(SourceJson, EncodesExactlyOneLineWithOrderedMembers) {
  const TargetQuery query{{{.id = 7,
                            .channel = "model",
                            .artifact_id = "art-0042",
                            .version = {.major = 2, .minor = 1, .patch = 0},
                            .code = ResultCode::applied,
                            .detail = std::nullopt,
                            .at = WallTime{std::chrono::milliseconds{1'767'225'900'000}}}}};
  EXPECT_EQ(encode_target_query(query), source_fixture("query.json"));
  EXPECT_EQ(encode_target_query({}), "{\"unacknowledged_results\":[]}\n");
}

TEST(SourceJson, EncodesFrozenDetailAndEscapesStrings) {
  const TargetQuery query{{{.id = 8,
                            .channel = "image",
                            .artifact_id = "an\n\"id",
                            .version = {.major = 1, .minor = 0, .patch = 0},
                            .code = ResultCode::rolled_back,
                            .detail = "frozen",
                            .at = WallTime{}}}};
  const auto encoded = encode_target_query(query);
  EXPECT_NE(encoded.find(R"("artifact_id":"an\n\"id")"), std::string::npos);
  EXPECT_NE(encoded.find(R"("code":"rolled_back","detail":"frozen")"), std::string::npos);
}

TEST(SourceJson, DecodesFullAnswerAndIgnoresUnknownMembers) {
  const auto decoded = decode_target_answer(source_fixture("answer_full.json"));
  ASSERT_TRUE(decoded) << decoded.error().message;
  const TargetAnswer expected{
      .targets = {{.channel = "model",
                   .artifact_id = "art-0043",
                   .name = "example-model",
                   .version = {.major = 2, .minor = 2, .patch = 0},
                   .manifest_url = "https://updates.example.com/a/43/manifest.json",
                   .signature_url = "https://updates.example.com/a/43/manifest.json.sig",
                   .bundle_url = std::nullopt},
                  {.channel = "image",
                   .artifact_id = "art-0050",
                   .name = "example-image",
                   .version = {.major = 4, .minor = 1, .patch = 0},
                   .manifest_url = std::nullopt,
                   .signature_url = std::nullopt,
                   .bundle_url = "https://updates.example.com/a/50/bundle.raucb"}},
      .frozen = {{.channel = "app",
                  .artifact_id = "art-0031",
                  .version = {.major = 1, .minor = 3, .patch = 0}}},
      .timed_out_images = {{.channel = "base",
                            .artifact_id = "art-0049",
                            .version = {.major = 4, .minor = 0, .patch = 0}},
                           {.channel = "base",
                            .artifact_id = "art-0048",
                            .version = {.major = 4, .minor = 0, .patch = 0}}},
      .acknowledged_result_id = 7};
  EXPECT_EQ(decoded.value(), expected);
}

TEST(SourceJson, DefaultsOptionalMembersAndAcceptsNullOrUnsignedAcknowledgement) {
  const auto empty = decode_target_answer(source_fixture("answer_empty.json"));
  ASSERT_TRUE(empty) << empty.error().message;
  EXPECT_EQ(empty.value(), TargetAnswer{});

  const auto null = decode_target_answer(R"({"targets":[],"acknowledged_result_id":null})");
  ASSERT_TRUE(null) << null.error().message;
  EXPECT_EQ(null.value(), TargetAnswer{});

  const auto zero = decode_target_answer(R"({"targets":[],"acknowledged_result_id":0})");
  ASSERT_TRUE(zero) << zero.error().message;
  EXPECT_EQ(zero.value().acknowledged_result_id, 0U);

  const auto maximum =
      decode_target_answer(R"({"targets":[],"acknowledged_result_id":18446744073709551615})");
  ASSERT_TRUE(maximum) << maximum.error().message;
  EXPECT_EQ(maximum.value().acknowledged_result_id, std::numeric_limits<std::uint64_t>::max());
}

TEST(SourceJson, LeavesTargetLocationCombinationsToTheCaller) {
  const auto decoded = decode_target_answer(R"({"targets":[
    {"channel":"example","name":"example","artifact_id":"xyz","version":"1.2.3","extra":42}],
    "frozen":[{"channel":"example","artifact_id":"uvw","version":"0.1.2","extra":[]}]
  })");
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(
      decoded.value().targets,
      (std::vector<ChannelTarget>{
          {"example", "xyz", "example", {1, 2, 3}, std::nullopt, std::nullopt, std::nullopt}}));
  EXPECT_EQ(decoded.value().frozen, (std::vector<FrozenVersion>{{"example", "uvw", {0, 1, 2}}}));
}

TEST(SourceJson, TimedOutImagesRequireCompleteIdentity) {
  const auto empty = decode_target_answer(R"({"targets":[],"timed_out_images":[]})");
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty.value().timed_out_images.empty());

  constexpr std::array kInvalid{
      R"("4.0.0")",
      R"(null)",
      R"({})",
      R"({"channel":"","artifact_id":"id","version":"4.0.0"})",
      R"({"channel":"os","artifact_id":"","version":"4.0.0"})",
      R"({"channel":"os","artifact_id":null,"version":"4.0.0"})",
      R"({"channel":1,"artifact_id":"id","version":"4.0.0"})",
      R"({"channel":"os","artifact_id":"id","version":4})",
      R"({"channel":"os","artifact_id":"id","version":"4.0"})",
  };
  for (const auto* entry : kInvalid) {
    SCOPED_TRACE(entry);
    const auto decoded =
        decode_target_answer(std::string{R"({"targets":[],"timed_out_images":[)"} + entry + "]}");
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
}

TEST(SourceJson, RecognizesTheDedicatedIdentityDenial) {
  const auto denied = decode_target_answer(R"({"error":"edge_not_active"})");
  ASSERT_FALSE(denied);
  EXPECT_EQ(denied.error().code, Errc::edge_not_active);
  EXPECT_EQ(to_string(denied.error().code), "edge_not_active");
  EXPECT_TRUE(decode_target_answer(R"({"targets":[],"error":"edge_not_active"})"));
}

TEST(SourceJson, RejectsOtherSourceErrorObjects) {
  for (const auto* input :
       {R"({"error":"forbidden"})", R"({"error":null})", R"({"error":{"code":"edge_not_active"}})",
        R"({"error":"edge_not_active","extra":true})"}) {
    SCOPED_TRACE(input);
    const auto decoded = decode_target_answer(input);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
}

TEST(SourceJson, RejectsInvalidAnswerFixtures) {
  for (const auto* fixture :
       {"answer_bad_version.json", "answer_duplicate_channel.json", "answer_no_targets.json"}) {
    SCOPED_TRACE(fixture);
    const auto decoded = decode_target_answer(source_fixture(fixture));
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
}

TEST(SourceJson, RejectsMalformedTextAndWrongFieldTypes) {
  constexpr std::array invalid{
      "not json",
      "[]",
      R"({"targets":{}})",
      R"({"targets":[null]})",
      R"({"targets":[{"channel":"app","artifact_id":"abc","version":"1.2.3"}]})",
      R"({"targets":[{"channel":1,"artifact_id":"abc","name":"example","version":"1.2.3"}]})",
      R"({"targets":[{"channel":"app","artifact_id":"abc","name":"example","version":"1.2.3","manifest_url":null}]})",
      R"({"targets":[],"frozen":null})",
      R"({"targets":[],"frozen":[{"channel":"app","artifact_id":0,"version":"1.2.3"}]})",
      R"({"targets":[],"frozen":[{"channel":"app","artifact_id":"abc","version":"1.2"}]})",
      R"({"targets":[],"timed_out_images":null})",
      R"({"targets":[],"timed_out_images":["1.2"]})",
      R"({"targets":[],"timed_out_images":[123]})",
      R"({"targets":[],"acknowledged_result_id":-1})",
      R"({"targets":[],"acknowledged_result_id":1.0})",
      R"({"targets":[],"acknowledged_result_id":18446744073709551616})",
  };
  for (const auto* input : invalid) {
    SCOPED_TRACE(input);
    const auto decoded = decode_target_answer(input);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error().code, Errc::parse_failed);
  }
  const auto with_nul = decode_target_answer(
      std::string_view{"{\"targets\":[]}\0true", sizeof("{\"targets\":[]}\0true") - 1});
  ASSERT_FALSE(with_nul);
  EXPECT_EQ(with_nul.error().code, Errc::parse_failed);
}

}  // namespace
}  // namespace phm::runtime::update
