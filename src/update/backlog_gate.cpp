// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/update/backlog_gate.hpp"

#include <utility>

namespace phm::runtime::update {
namespace {

// The application and the gate read the same clock, so a time further ahead
// than this means that the clock was set back or that the time is wrong. The
// age of such a time tells nothing, so it must not hold a download.
constexpr std::chrono::seconds kFutureTolerance{5};

BacklogDecision unavailable(std::string detail) {
  return {.reason = BacklogReason::probe_unavailable, .detail = std::move(detail)};
}

}  // namespace

BacklogGate::BacklogGate(HealthCheck& health_check, const Clock& clock,
                         std::chrono::seconds health_check_interval,
                         std::chrono::seconds backlog_wait_max)
    : health_check_{&health_check},
      clock_{&clock},
      health_check_interval_{health_check_interval},
      backlog_wait_max_{backlog_wait_max} {}

BacklogDecision BacklogGate::evaluate(bool application_stopped_incompatible) {
  if (application_stopped_incompatible) {
    return {.reason = BacklogReason::no_compatible_version};
  }
  const auto probe = health_check_->read_probe();
  if (!probe) {
    return unavailable(probe.error().message);
  }
  auto decision = decide(probe.value());
  decision.reconnect_seen = note_link(probe.value().link);
  return decision;
}

BacklogDecision BacklogGate::decide(const health::ProbeData& probe) const {
  const auto now = clock_->wall_now();
  if (!probe.written_at || now - *probe.written_at > 2 * health_check_interval_) {
    return unavailable("the probe file is stale");
  }
  if (*probe.written_at > now + kFutureTolerance) {
    return unavailable("the probe file was written in the future");
  }
  if (!probe.link || !probe.upload_backlog) {
    return unavailable("the probe file has no valid link and upload_backlog");
  }
  const auto& link = *probe.link;
  const auto& oldest = probe.upload_backlog->oldest_pending_queued_at;
  BacklogDecision decision{.reconnect_at = link.up_since, .oldest_pending_queued_at = oldest};
  if (!link.up) {
    decision.reason = BacklogReason::link_down;
  } else if (!link.up_since) {
    return unavailable("the probe file does not tell since when the link is up");
  } else if (*link.up_since > now + kFutureTolerance) {
    return unavailable("the link came up in the future");
  } else if (!oldest || *oldest > *link.up_since) {
    decision.reason = BacklogReason::backlog_delivered;
  } else if (now - *link.up_since > backlog_wait_max_) {
    decision.reason = BacklogReason::wait_capped;
  } else {
    decision.reason = BacklogReason::waiting_for_backlog;
    decision.may_download = false;
  }
  return decision;
}

bool BacklogGate::note_link(const std::optional<health::LinkStatus>& link) {
  if (!link) {
    return false;
  }
  const auto previous = std::exchange(last_link_, link);
  return previous && link->up && (!previous->up || previous->up_since != link->up_since);
}

}  // namespace phm::runtime::update
