// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/update/backlog_gate.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <string_view>

#include "support/fake_clock.hpp"

namespace phm::runtime::update {
namespace {

using namespace std::chrono_literals;

WallTime at(std::string_view time_of_day) {
  const auto time = parse_wall_time("2026-01-01T" + std::string{time_of_day} + "Z");
  if (!time) {
    ADD_FAILURE() << "bad test time " << time_of_day;
    return {};
  }
  return *time;
}

std::string quoted(std::string_view time_of_day) {
  return time_of_day == "null" ? "null" : "\"2026-01-01T" + std::string{time_of_day} + "Z\"";
}

// Public members keep the test doubles short.
// NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
// Parses the JSON it is given on each read, as the reader of the file does.
class FakeProbe final : public HealthCheck {
 public:
  Expected<health::ProbeData> read_probe() override {
    ++reads;
    return json.empty() ? make_error(Errc::not_found, "/run/example/probe.json: not found")
                        : health::parse_probe_data(json);
  }
  void write(const std::string& members, std::string_view written_at = "00:10:00.000") {
    json = R"({"format_version":1,"written_at":)" + quoted(written_at) + members + "}";
  }
  // A connection that is up since `up_since`, with uploads waiting since `oldest`.
  void write_up(std::string_view up_since, std::string_view oldest,
                std::string_view written_at = "00:10:00.000") {
    write(R"(,"link":{"up":true,"up_since":)" + quoted(up_since) +
              R"(},"upload_backlog":{"oldest_pending_queued_at":)" + quoted(oldest) + "}",
          written_at);
  }

  std::string json;
  int reads = 0;
};

struct Gate {
  explicit Gate(std::string_view now) : clock{at(now)} {}
  FakeProbe probe;
  test::FakeClock clock;
  BacklogGate gate{probe, clock, 60s, 3600s};
};
// NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

void expect_download(const BacklogDecision& decision, BacklogReason reason) {
  EXPECT_TRUE(decision.may_download);
  EXPECT_EQ(decision.reason, reason) << decision.detail;
  EXPECT_EQ(decision.detail.empty(), reason != BacklogReason::probe_unavailable);
}

void expect_hold(const BacklogDecision& decision) {
  EXPECT_FALSE(decision.may_download);
  EXPECT_EQ(decision.reason, BacklogReason::waiting_for_backlog) << decision.detail;
}

TEST(BacklogGateTest, HoldsUntilTheBacklogFromTheReconnectIsDelivered) {
  Gate test{"00:10:30.000"};
  test.probe.write_up("00:02:00.000", "00:01:30.000");
  const auto held = test.gate.evaluate(false);
  expect_hold(held);
  EXPECT_EQ(held.reconnect_at, at("00:02:00.000"));
  EXPECT_EQ(held.oldest_pending_queued_at, at("00:01:30.000"));

  test.probe.write_up("00:02:00.000", "00:02:00.000");
  expect_hold(test.gate.evaluate(false));
  test.probe.write_up("00:02:00.000", "00:02:00.001");
  expect_download(test.gate.evaluate(false), BacklogReason::backlog_delivered);
  test.probe.write_up("00:02:00.000", "null");
  expect_download(test.gate.evaluate(false), BacklogReason::backlog_delivered);
}

TEST(BacklogGateTest, DoesNotHoldWhileTheLinkIsDown) {
  Gate test{"00:10:30.000"};
  test.probe.write(R"(,"link":{"up":false,"up_since":null},)"
                   R"("upload_backlog":{"oldest_pending_queued_at":"2026-01-01T00:01:30.000Z"})");
  expect_download(test.gate.evaluate(false), BacklogReason::link_down);
}

TEST(BacklogGateTest, DoesNotReadTheProbeOfAnApplicationWithoutACompatibleVersion) {
  Gate test{"00:10:30.000"};
  test.probe.write_up("00:02:00.000", "00:01:30.000");
  expect_download(test.gate.evaluate(true), BacklogReason::no_compatible_version);
  EXPECT_EQ(test.probe.reads, 0);
}

TEST(BacklogGateTest, AnUnusableProbeDoesNotHold) {
  Gate test{"00:10:30.000"};
  expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);
  test.probe.json = "{";
  expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);

  const std::string link = R"(,"link":{"up":true,"up_since":"2026-01-01T00:02:00.000Z"})";
  const std::string backlog =
      R"(,"upload_backlog":{"oldest_pending_queued_at":"2026-01-01T00:01:30.000Z"})";
  for (const auto& members : {
           std::string{},
           link,
           backlog,
           link + R"(,"upload_backlog":null)",
           link + R"(,"upload_backlog":{})",
           link + R"(,"upload_backlog":{"oldest_pending_queued_at":"yesterday"})",
           backlog + R"(,"link":[])",
           backlog + R"(,"link":{"up":"yes","up_since":null})",
           backlog + R"(,"link":{"up":true})",
           backlog + R"(,"link":{"up":true,"up_since":null})",
           backlog + R"(,"link":{"up":true,"up_since":5})",
       }) {
    SCOPED_TRACE(members);
    test.probe.write(members);
    EXPECT_TRUE(test.probe.read_probe()) << "the other checks still need the probe";
    expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);
  }
}

TEST(BacklogGateTest, AProbeIsFreshForTwoCheckIntervals) {
  Gate test{"00:12:00.000"};
  test.probe.write_up("00:02:00.000", "00:01:30.000");
  expect_hold(test.gate.evaluate(false));
  test.clock.advance(1ms);
  expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);
  test.probe.write_up("00:02:00.000", "00:01:30.000", "00:12:00.000");
  expect_hold(test.gate.evaluate(false));
  test.probe.write_up("00:02:00.000", "00:01:30.000", "null");
  expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);
}

TEST(BacklogGateTest, TheWaitIsCapped) {
  Gate test{"01:02:00.000"};
  test.probe.write_up("00:02:00.000", "00:01:30.000", "01:01:50.000");
  expect_hold(test.gate.evaluate(false));
  test.clock.advance(1ms);
  expect_download(test.gate.evaluate(false), BacklogReason::wait_capped);
}

TEST(BacklogGateTest, ToleratesTimesSlightlyInTheFuture) {
  Gate test{"00:10:00.000"};
  test.probe.write_up("00:02:00.000", "00:01:30.000", "00:10:05.000");
  expect_hold(test.gate.evaluate(false));
  test.probe.write_up("00:10:05.000", "00:01:30.000", "00:10:05.000");
  expect_hold(test.gate.evaluate(false));
}

TEST(BacklogGateTest, AProbeWrittenInTheFutureDoesNotHold) {
  Gate test{"00:10:00.000"};
  test.probe.write_up("00:02:00.000", "00:01:30.000", "00:10:05.001");
  expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);
}

TEST(BacklogGateTest, AReconnectInTheFutureDoesNotHold) {
  Gate test{"00:10:00.000"};
  test.probe.write_up("00:10:05.001", "00:01:30.000");
  expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);
}

TEST(BacklogGateTest, AClockSteppedBackDuringTheWaitEndsTheHold) {
  Gate test{"00:10:30.000"};
  test.probe.write_up("00:02:00.000", "00:01:30.000");
  expect_hold(test.gate.evaluate(false));
  test.clock.advance(-5min);
  expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);

  // The application writes again on the new time, which is now before the reconnect.
  test.clock.advance(-4min);
  test.probe.write_up("00:02:00.000", "00:01:30.000", "00:01:30.000");
  expect_download(test.gate.evaluate(false), BacklogReason::probe_unavailable);
}

TEST(BacklogGateTest, ReportsEachReconnectOnce) {
  Gate test{"00:10:30.000"};
  test.probe.write_up("00:02:00.000", "null");
  EXPECT_FALSE(test.gate.evaluate(false).reconnect_seen);
  test.probe.write(R"(,"link":{"up":false,"up_since":null},)"
                   R"("upload_backlog":{"oldest_pending_queued_at":null})");
  EXPECT_FALSE(test.gate.evaluate(false).reconnect_seen);

  test.clock.advance(10min);
  test.probe.write_up("00:20:00.000", "00:15:00.000", "00:20:10.000");
  const auto back = test.gate.evaluate(false);
  expect_hold(back);
  EXPECT_TRUE(back.reconnect_seen);
  test.probe.write_up("00:20:00.000", "00:20:10.000", "00:20:10.000");
  const auto delivered = test.gate.evaluate(false);
  expect_download(delivered, BacklogReason::backlog_delivered);
  EXPECT_FALSE(delivered.reconnect_seen);

  // A short interruption between two evaluations shows only in up_since.
  test.probe.write_up("00:20:20.000", "00:20:15.000", "00:20:25.000");
  EXPECT_TRUE(test.gate.evaluate(false).reconnect_seen);
}

}  // namespace
}  // namespace phm::runtime::update
