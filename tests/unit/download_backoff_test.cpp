// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <chrono>
#include <phm/runtime/download/backoff.hpp>

#include "support/fake_clock.hpp"
#include "support/sequence_random_source.hpp"

namespace phm::runtime::download {
namespace {

using namespace std::chrono_literals;

TEST(DownloadBackoff, UsesSteadyDeadlineAndDoublesWithinTheJitterBounds) {
  test::FakeClock clock;
  test::SequenceRandomSource random{test::RandomPoint::low, test::RandomPoint::midpoint,
                                    test::RandomPoint::high};
  Backoff backoff{2s, 5s, random, clock};
  EXPECT_TRUE(backoff.may_attempt());
  EXPECT_EQ(backoff.record_failure(), 1s);
  EXPECT_FALSE(backoff.may_attempt());
  clock.advance(999ms);
  EXPECT_FALSE(backoff.may_attempt());
  clock.advance(1ms);
  EXPECT_TRUE(backoff.may_attempt());
  EXPECT_EQ(backoff.record_failure(), 3s);
  EXPECT_EQ(backoff.current_interval(), 5s);
  clock.advance(3s);
  EXPECT_EQ(backoff.record_failure(), 5s);
  EXPECT_EQ(backoff.current_interval(), 5s);
  backoff.record_success();
  EXPECT_TRUE(backoff.may_attempt());
  EXPECT_EQ(backoff.current_interval(), 2s);
}

TEST(DownloadBackoff, CapsTheInitialIntervalAndKeepsSeededJitterInRange) {
  test::FakeClock clock;
  MtRandomSource random{42};
  Backoff backoff{8s, 1s, random, clock};
  for (int index = 0; index < 16; ++index) {
    const auto wait = backoff.record_failure();
    EXPECT_GE(wait, 500ms);
    EXPECT_LE(wait, 1s);
    clock.advance(wait);
  }
  EXPECT_EQ(backoff.current_interval(), 1s);
  backoff.record_success();
  EXPECT_EQ(backoff.current_interval(), 1s);
}

}  // namespace
}  // namespace phm::runtime::download
