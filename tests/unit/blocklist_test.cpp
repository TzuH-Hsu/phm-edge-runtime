// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/state/blocklist.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>

namespace phm::runtime::state {
namespace {

constexpr Version kVersion{.major = 1, .minor = 4, .patch = 0};
constexpr WallTime kNow{std::chrono::sys_days{std::chrono::year{2026} / 1 / 1}};

bool is_added(ResultCode code) {
  const auto document =
      Blocklist::add_for_result(StateDocument{}, "app", "art-0032", kVersion, code, kNow);
  EXPECT_EQ(document.blocklist.size(), Blocklist::blocks(code) ? 1U : 0U) << to_string(code);
  return Blocklist::contains(document, "app", "art-0032", kVersion);
}

TEST(BlocklistTest, AddsThePackagesThatFailed) {
  for (const auto code : {ResultCode::rolled_back_health, ResultCode::rolled_back_boot,
                          ResultCode::rolled_back_manual, ResultCode::rolled_back_load,
                          ResultCode::rejected_signature, ResultCode::rejected_channel,
                          ResultCode::rejected_manifest, ResultCode::rejected_hash}) {
    EXPECT_TRUE(is_added(code)) << to_string(code);
  }
}

TEST(BlocklistTest, DoesNotAddTheOtherResults) {
  for (const auto code :
       {ResultCode::applied, ResultCode::confirmed, ResultCode::rejected_incompatible,
        ResultCode::rejected_downgrade, ResultCode::rejected_upgrade_path,
        ResultCode::rejected_blacklisted, ResultCode::rejected_unavailable,
        ResultCode::rolled_back_dependency, ResultCode::rolled_back}) {
    EXPECT_FALSE(is_added(code)) << to_string(code);
  }
}

TEST(BlocklistTest, KeepsArtifactsWithTheSameVersionApart) {
  auto document = Blocklist::add_for_result(StateDocument{}, "app", "art-0032", kVersion,
                                            ResultCode::rolled_back_health, kNow);
  EXPECT_FALSE(Blocklist::contains(document, "app", "art-0033", kVersion));
  EXPECT_FALSE(Blocklist::contains(document, "model", "art-0032", kVersion));
  document = Blocklist::add_for_result(document, "app", "art-0033", kVersion,
                                       ResultCode::rejected_hash, kNow);
  ASSERT_EQ(document.blocklist.size(), 2U);
  EXPECT_EQ(document.blocklist.back(), (BlocklistEntry{.channel = "app",
                                                       .artifact_id = "art-0033",
                                                       .version = kVersion,
                                                       .code = "rejected_hash",
                                                       .at = kNow}));
}

TEST(BlocklistTest, KeepsTheFirstReason) {
  const auto document = Blocklist::add_for_result(StateDocument{}, "app", "art-0032", kVersion,
                                                  ResultCode::rolled_back_health, kNow);
  EXPECT_EQ(Blocklist::add_for_result(document, "app", "art-0032", kVersion,
                                      ResultCode::rejected_hash, kNow),
            document);
}

TEST(BlocklistTest, AFrozenVersionInTrialStaysInTrial) {
  StateDocument before;
  before.channels["app"] = {.kind = ChannelKind::application,
                            .state = ChannelState::trial,
                            .current = kVersion,
                            .current_artifact_id = "art-0032"};
  const std::array frozen{
      update::FrozenVersion{.channel = "app", .artifact_id = "art-0032", .version = kVersion},
      update::FrozenVersion{.channel = "app", .artifact_id = "art-0032", .version = kVersion}};

  const auto after = Blocklist::add_frozen(before, frozen, kNow);

  ASSERT_EQ(after.blocklist.size(), 1U);
  EXPECT_EQ(after.blocklist.front().code, "frozen");
  EXPECT_EQ(after.channels, before.channels);
  const auto decoded = decode_state_document(encode_state_document(after));
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded.value().blocklist, after.blocklist);
}

}  // namespace
}  // namespace phm::runtime::state
