// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <phm/runtime/health/probe_file.hpp>
#include <phm/runtime/update/backlog_gate.hpp>
#include <string>

#include "support/fake_clock.hpp"

namespace phm::runtime::update {
namespace {

using namespace std::chrono_literals;

std::filesystem::path fixture(const std::string& name) {
  return std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / "backlog_gate" / (name + ".json");
}

BacklogDecision decide(const std::filesystem::path& path) {
  health::ProbeFile probe{path};
  const test::FakeClock clock{parse_wall_time("2026-01-01T00:10:30.000Z").value_or(WallTime{})};
  return BacklogGate{probe, clock, 60s, 3600s}.evaluate(false);
}

struct Case {
  std::string name;
  BacklogReason reason;
};

class ProbeFileBacklogTest : public ::testing::TestWithParam<Case> {};

TEST_P(ProbeFileBacklogTest, DecidesFromTheFile) {
  const auto decision = decide(fixture(GetParam().name));
  EXPECT_EQ(decision.reason, GetParam().reason) << decision.detail;
  EXPECT_EQ(decision.may_download, GetParam().reason != BacklogReason::waiting_for_backlog);
}

INSTANTIATE_TEST_SUITE_P(
    Fixtures, ProbeFileBacklogTest,
    ::testing::Values(Case{"waiting", BacklogReason::waiting_for_backlog},
                      Case{"delivered", BacklogReason::backlog_delivered},
                      Case{"queued_after", BacklogReason::backlog_delivered},
                      Case{"queued_at_reconnect", BacklogReason::waiting_for_backlog},
                      Case{"link_down", BacklogReason::link_down},
                      Case{"no_link_member", BacklogReason::probe_unavailable},
                      Case{"malformed_link", BacklogReason::probe_unavailable}),
    [](const auto& tested) { return tested.param.name; });

TEST(ProbeBacklogTest, AMissingFileIsNamedInTheDetail) {
  const auto decision = decide(fixture("does_not_exist"));
  EXPECT_TRUE(decision.may_download);
  EXPECT_EQ(decision.reason, BacklogReason::probe_unavailable);
  EXPECT_NE(decision.detail.find("does_not_exist.json"), std::string::npos) << decision.detail;
}

TEST(ProbeBacklogTest, AMalformedMemberLeavesTheRestOfTheProbe) {
  health::ProbeFile file{fixture("malformed_link")};
  const auto probe = file.read_probe();
  ASSERT_TRUE(probe) << probe.error().message;
  EXPECT_FALSE(probe.value().link);
  EXPECT_EQ(probe.value().upload_backlog, health::UploadBacklog{});
  EXPECT_TRUE(probe.value().sampling_active);

  const auto other = health::parse_probe_data(
      R"({"format_version":1,"link":{"up":false,"up_since":null},"upload_backlog":[]})");
  ASSERT_TRUE(other) << other.error().message;
  EXPECT_EQ(other.value().link, health::LinkStatus{});
  EXPECT_FALSE(other.value().upload_backlog);
}

TEST(ProbeBacklogTest, UnknownMembersAreIgnored) {
  const auto probe = health::parse_probe_data(
      R"({"format_version":1,"link":{"up":false,"up_since":null,"kind":"wired"},)"
      R"("upload_backlog":{"oldest_pending_queued_at":null,"count":0}})");
  ASSERT_TRUE(probe) << probe.error().message;
  EXPECT_TRUE(probe.value().link);
  EXPECT_TRUE(probe.value().upload_backlog);
}

}  // namespace
}  // namespace phm::runtime::update
