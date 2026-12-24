// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/state/result_log.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <vector>

namespace phm::runtime::state {
namespace {

constexpr Version kVersion{.major = 1, .minor = 4, .patch = 0};
constexpr WallTime kNow{std::chrono::sys_days{std::chrono::year{2026} / 1 / 1}};

StateDocument append(const StateDocument& document, ResultCode code) {
  auto next = ResultLog::append(
      document, {.channel = "app", .artifact_id = "art-0032", .version = kVersion, .code = code},
      kNow);
  EXPECT_TRUE(next);
  return next ? next.value() : document;
}

std::vector<std::uint64_t> ids(const StateDocument& document) {
  std::vector<std::uint64_t> found;
  found.reserve(document.unacknowledged_results.size());
  for (const auto& record : document.unacknowledged_results) {
    found.push_back(record.id);
  }
  return found;
}

StateDocument reboot(const StateDocument& document) {
  auto read = decode_state_document(encode_state_document(document));
  EXPECT_TRUE(read);
  return read ? read.value() : StateDocument{};
}

TEST(ResultLogTest, AppendsInOrderAndNeverReplaces) {
  auto document = append(StateDocument{}, ResultCode::rolled_back_health);
  document = append(document, ResultCode::rejected_blacklisted);
  ASSERT_EQ(ids(document), (std::vector<std::uint64_t>{1, 2}));
  EXPECT_EQ(document.unacknowledged_results.front(),
            (ResultRecord{.id = 1,
                          .channel = "app",
                          .artifact_id = "art-0032",
                          .version = kVersion,
                          .code = ResultCode::rolled_back_health,
                          .detail = {},
                          .at = kNow}));
}

TEST(ResultLogTest, IdsKeepRisingAfterARebootWithNothingLeft) {
  auto document = append(append(StateDocument{}, ResultCode::applied), ResultCode::confirmed);
  document = reboot(ResultLog::acknowledge(document, 2));
  EXPECT_TRUE(ids(document).empty());
  EXPECT_EQ(ids(append(document, ResultCode::applied)), (std::vector<std::uint64_t>{3}));
}

TEST(ResultLogTest, AnAcknowledgementDropsTheRecordsUpToItsId) {
  StateDocument document;
  for (int i = 0; i < 3; ++i) {
    document = append(document, ResultCode::applied);
  }
  const auto acknowledged = ResultLog::acknowledge(document, 2);
  EXPECT_EQ(ids(acknowledged), (std::vector<std::uint64_t>{3}));
  EXPECT_EQ(acknowledged.acknowledged_result_id, 2U);
  EXPECT_EQ(ResultLog::acknowledge(acknowledged, 1), acknowledged);
  EXPECT_EQ(ResultLog::acknowledge(acknowledged, 4), acknowledged) << "never issued";
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(ResultLogTest, TheDetailMatchesTheCode) {
  const auto append_with = [](ResultCode code, std::optional<std::string> detail) {
    return ResultLog::append(StateDocument{},
                             {.channel = "image",
                              .artifact_id = "art-0050",
                              .version = kVersion,
                              .code = code,
                              .detail = std::move(detail)},
                             kNow);
  };
  const auto frozen = append_with(ResultCode::rolled_back, "frozen");
  ASSERT_TRUE(frozen);
  EXPECT_EQ(frozen.value().unacknowledged_results.front().detail, "frozen");
  EXPECT_TRUE(append_with(ResultCode::rejected_manifest, {}));
  EXPECT_TRUE(append_with(ResultCode::rejected_manifest, "local_copy"));
  for (const auto& refused :
       {append_with(ResultCode::rolled_back, {}), append_with(ResultCode::rolled_back, "other"),
        append_with(ResultCode::applied, "frozen"),
        append_with(ResultCode::rejected_signature, "local_copy"),
        append_with(ResultCode::rejected_manifest, "frozen")}) {
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().code, Errc::invalid_argument);
  }
}

}  // namespace
}  // namespace phm::runtime::state
