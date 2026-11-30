// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <phm/runtime/download/poller.hpp>
#include <utility>
#include <vector>

#include "support/download_registration.hpp"
#include "support/sequence_random_source.hpp"

namespace phm::runtime::download {
namespace {

using namespace std::chrono_literals;

class FakeTargetSource final : public update::Source {
 public:
  Expected<update::TargetAnswer> query_targets(const update::TargetQuery& query) override {
    queries_.push_back(query);
    if (error_) {
      return Unexpected<Error>{*error_};
    }
    return answer_;
  }

  void fail_with(Errc code) { error_ = Error{.code = code}; }
  void answer_with(update::TargetAnswer answer) {
    answer_ = std::move(answer);
    error_.reset();
  }
  [[nodiscard]] const auto& queries() const { return queries_; }

 private:
  std::vector<update::TargetQuery> queries_;
  update::TargetAnswer answer_;
  std::optional<Error> error_;
};

using DownloadPoller = test::DownloadRegistrationFixture;

TEST_F(DownloadPoller, SendsUnacknowledgedResultsAtConfiguredCadence) {
  const auto state = open_store();
  ASSERT_TRUE(state);
  RegistrationCacheFile registration{cache_path()};
  RegistrationGate gate{registration, *state.value()};
  FakeTargetSource source;
  MtRandomSource random{53};
  Backoff backoff{2s, 8s, random, clock()};
  TargetPoller poller{source, gate, backoff, clock(), 5s};
  constexpr Version version{.major = 2};
  const update::TargetQuery query{
      .unacknowledged_results = {{.id = 1,
                                  .channel = "model",
                                  .artifact_id = "artifact",
                                  .version = version,
                                  .code = ResultCode::rejected_unavailable,
                                  .detail = std::nullopt,
                                  .at = {}}}};
  EXPECT_TRUE(poller.poll_if_due(query).value().registration_error);
  cache(R"({"status":"pending"})");
  clock().advance(5s);
  EXPECT_EQ(poller.poll_if_due(query).value().status, PollStatus::not_in_service);
  EXPECT_TRUE(source.queries().empty());
  cache(test::active_cache);
  clock().advance(5s);
  EXPECT_EQ(poller.poll_if_due(query).value().status, PollStatus::answered);
  clock().advance(4999ms);
  EXPECT_EQ(poller.poll_if_due(query).value().status, PollStatus::not_due);
  clock().advance(1ms);
  EXPECT_EQ(poller.poll_if_due(query).value().status, PollStatus::answered);
  ASSERT_EQ(source.queries().size(), 2U);
  EXPECT_EQ(source.queries().front().unacknowledged_results, query.unacknowledged_results);
}

TEST_F(DownloadPoller, RecheckUsesBackoffAndFullIdentityAndReturnsWholeAnswer) {
  cache(test::active_cache);
  const auto state = open_store();
  ASSERT_TRUE(state);
  RegistrationCacheFile registration{cache_path()};
  RegistrationGate gate{registration, *state.value()};
  FakeTargetSource source;
  test::SequenceRandomSource random{test::RandomPoint::high};
  Backoff backoff{2s, 8s, random, clock()};
  TargetPoller poller{source, gate, backoff, clock(), 30s};
  constexpr Version version{.major = 2};
  const update::ChannelTarget target{.channel = "model",
                                     .artifact_id = "artifact",
                                     .name = "example",
                                     .version = version,
                                     .manifest_url = "/old",
                                     .signature_url = std::nullopt,
                                     .bundle_url = std::nullopt};
  source.fail_with(Errc::network_failed);
  EXPECT_EQ(poller.poll_if_due({}).error().code, Errc::network_failed);
  EXPECT_EQ(poller.next_due(), clock().steady_now() + 2s);
  EXPECT_EQ(poller.recheck(target, {}).error().code, Errc::busy);
  EXPECT_EQ(source.queries().size(), 1U);
  clock().advance(2s);
  auto updated = target;
  updated.manifest_url = "/new";
  update::TargetAnswer answer{
      .targets = {updated}, .frozen = {}, .timed_out_images = {}, .acknowledged_result_id = 7};
  source.answer_with(answer);
  const auto rechecked = poller.recheck(target, {});
  ASSERT_TRUE(rechecked);
  EXPECT_TRUE(rechecked.value().still_current);
  EXPECT_EQ(rechecked.value().answer, answer);
  EXPECT_EQ(backoff.current_interval(), 2s);
  answer.frozen.push_back(
      {.channel = target.channel, .artifact_id = target.artifact_id, .version = target.version});
  source.answer_with(answer);
  EXPECT_FALSE(poller.recheck(target, {}).value().still_current);
  answer.frozen.clear();
  answer.targets.front().artifact_id = "replacement";
  source.answer_with(answer);
  EXPECT_FALSE(poller.recheck(target, {}).value().still_current);
  cache(R"({"status":"retired"})");
  EXPECT_EQ(poller.recheck(target, {}).error().code, Errc::busy);
}

TEST_F(DownloadPoller, OnlyTypedDenialLatchesAcrossRestart) {
  cache(test::active_cache);
  RegistrationCacheFile registration{cache_path()};
  FakeTargetSource source;
  test::SequenceRandomSource random{test::RandomPoint::high, test::RandomPoint::high};
  {
    const auto state = open_store();
    ASSERT_TRUE(state);
    RegistrationGate gate{registration, *state.value()};
    Backoff backoff{2s, 8s, random, clock()};
    TargetPoller poller{source, gate, backoff, clock(), 30s};
    source.fail_with(Errc::network_failed);
    EXPECT_EQ(poller.poll_if_due({}).error().code, Errc::network_failed);
    EXPECT_TRUE(gate.check().value());
    clock().advance(2s);
    source.fail_with(Errc::edge_not_active);
    EXPECT_EQ(poller.poll_if_due({}).error().code, Errc::edge_not_active);
    EXPECT_TRUE(backoff.may_attempt());
  }
  const auto state = open_store();
  ASSERT_TRUE(state);
  RegistrationGate gate{registration, *state.value()};
  Backoff backoff{2s, 8s, random, clock()};
  TargetPoller poller{source, gate, backoff, clock(), 30s};
  source.answer_with({});
  EXPECT_EQ(poller.poll_if_due({}).value().status, PollStatus::not_in_service);
  EXPECT_EQ(source.queries().size(), 2U);
  cache(test::renewed_cache);
  clock().advance(30s);
  EXPECT_EQ(poller.poll_if_due({}).value().status, PollStatus::answered);
}

}  // namespace
}  // namespace phm::runtime::download
