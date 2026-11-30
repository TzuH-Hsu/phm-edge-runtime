// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/download/backoff.hpp"
#include "phm/runtime/download/registration.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/update/source.hpp"

namespace phm::runtime::download {

enum class PollStatus : std::uint8_t {
  answered,         // the source answered; answer is set
  not_due,          // update.poll_interval_s has not elapsed since the last query
  waiting_backoff,  // a backoff wait after a failure is pending
  not_in_service,   // registration not active, or unreadable (registration_error set)
};

struct PollOutcome {
  PollStatus status = PollStatus::not_due;
  std::optional<update::TargetAnswer> answer;
  std::optional<Error> registration_error;  // for the supervisor's log
};

struct RecheckOutcome {
  bool still_current = false;   // same channel, artifact_id and version as the staged target
  update::TargetAnswer answer;  // handled like a poll answer (frozen, timed out, acknowledgement)
};

class TargetPoller {
 public:
  TargetPoller(update::Source& source, RegistrationGate& registration, Backoff& backoff,
               const Clock& clock, std::chrono::seconds poll_interval);

  // Queries when due. Source failures start backoff. A typed identity denial
  // latches registration instead.
  [[nodiscard]] Expected<PollOutcome> poll_if_due(const update::TargetQuery& query);
  // When the next query is due (steady clock); the supervisor sleeps until then at most.
  [[nodiscard]] std::chrono::steady_clock::time_point next_due() const;
  // Bypasses the normal poll cadence. Returns busy when ineligible or in
  // backoff. The caller processes the returned answer before switching.
  [[nodiscard]] Expected<RecheckOutcome> recheck(const update::ChannelTarget& target,
                                                 const update::TargetQuery& query);

 private:
  [[nodiscard]] Expected<update::TargetAnswer> query_source(const update::TargetQuery& query);

  std::reference_wrapper<update::Source> source_;
  std::reference_wrapper<RegistrationGate> registration_;
  std::reference_wrapper<Backoff> backoff_;
  std::reference_wrapper<const Clock> clock_;
  std::chrono::seconds poll_interval_;
  std::chrono::steady_clock::time_point next_poll_ = std::chrono::steady_clock::time_point::min();
};

}  // namespace phm::runtime::download
