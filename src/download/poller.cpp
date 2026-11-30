// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <new>
#include <phm/runtime/download/poller.hpp>
#include <utility>

#include "download/schedule.hpp"

namespace phm::runtime::download {
namespace {

template <typename Target>
bool same_identity(const Target& candidate, const update::ChannelTarget& target) {
  return candidate.channel == target.channel && candidate.artifact_id == target.artifact_id &&
         candidate.version == target.version;
}

}  // namespace

TargetPoller::TargetPoller(update::Source& source, RegistrationGate& registration, Backoff& backoff,
                           const Clock& clock, std::chrono::seconds poll_interval)
    : source_{source},
      registration_{registration},
      backoff_{backoff},
      clock_{clock},
      poll_interval_{poll_interval} {}

Expected<update::TargetAnswer> TargetPoller::query_source(const update::TargetQuery& query) try {
  auto answer = source_.get().query_targets(query);
  if (answer) {
    backoff_.get().record_success();
  } else if (answer.error().code == Errc::edge_not_active) {
    if (auto denied = registration_.get().deny(); !denied) {
      return Unexpected<Error>{denied.error()};
    }
  } else {
    backoff_.get().record_failure();
  }
  return answer;
} catch (const std::bad_alloc&) {
  throw;
} catch (...) {
  backoff_.get().record_failure();
  return make_error(Errc::external_command_failed, "target query failed");
}

Expected<PollOutcome> TargetPoller::poll_if_due(const update::TargetQuery& query) {
  const auto now = clock_.get().steady_now();
  if (!backoff_.get().may_attempt()) {
    return PollOutcome{.status = PollStatus::waiting_backoff,
                       .answer = std::nullopt,
                       .registration_error = std::nullopt};
  }
  if (now < next_poll_) {
    return PollOutcome{};
  }
  const auto eligible = registration_.get().check();
  next_poll_ = detail::steady_after(now, detail::bounded_milliseconds(poll_interval_));
  if (!eligible || !eligible.value()) {
    return PollOutcome{
        .status = PollStatus::not_in_service,
        .answer = std::nullopt,
        .registration_error = eligible ? std::nullopt : std::optional{eligible.error()}};
  }

  auto answer = query_source(query);
  if (!answer) {
    if (answer.error().code != Errc::edge_not_active) {
      next_poll_ = now;
    }
    return Unexpected<Error>{answer.error()};
  }
  return PollOutcome{.status = PollStatus::answered,
                     .answer = std::move(answer).value(),
                     .registration_error = std::nullopt};
}

std::chrono::steady_clock::time_point TargetPoller::next_due() const {
  return std::max(next_poll_, backoff_.get().next_attempt());
}

Expected<RecheckOutcome> TargetPoller::recheck(const update::ChannelTarget& target,
                                               const update::TargetQuery& query) {
  const auto eligible = registration_.get().check();
  if (!eligible || !eligible.value()) {
    return make_error(Errc::busy, "registration does not permit a target recheck");
  }
  if (!backoff_.get().may_attempt()) {
    return make_error(Errc::busy, "target recheck is waiting for backoff");
  }

  auto answer = query_source(query);
  if (!answer) {
    return Unexpected<Error>{answer.error()};
  }
  const auto matches = [&target](const auto& entry) { return same_identity(entry, target); };
  const bool selected = std::ranges::any_of(answer.value().targets, matches);
  const bool frozen = std::ranges::any_of(answer.value().frozen, matches);
  return RecheckOutcome{.still_current = selected && !frozen, .answer = std::move(answer).value()};
}

}  // namespace phm::runtime::download
