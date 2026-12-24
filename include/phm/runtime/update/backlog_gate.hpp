// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/health/probe_data.hpp"
#include "phm/runtime/update/health_check.hpp"

namespace phm::runtime::update {

enum class BacklogReason : std::uint8_t {
  backlog_delivered,      // nothing pending was queued at or before the reconnect
  waiting_for_backlog,    // hold: such an upload is still pending
  link_down,              // the download meets this itself and backs off
  no_compatible_version,  // the application is stopped for lack of a compatible version
  probe_unavailable,      // probe missing, unusable, stale or incomplete; see detail
  wait_capped,            // the longest wait since the reconnect is over
};

struct BacklogDecision {
  bool may_download = true;  // false only for waiting_for_backlog
  BacklogReason reason = BacklogReason::backlog_delivered;
  // Explicit defaults support partial aggregate initialization.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<WallTime> reconnect_at{};              // the start of the current connection
  std::optional<WallTime> oldest_pending_queued_at{};  // as read
  bool reconnect_seen = false;  // the connection came back since the previous evaluate()
  std::string detail{};         // for the log; set for probe_unavailable
  // NOLINTEND(readability-redundant-member-init)
};

// Decides whether a download may start, so that the uploads that waited for the
// connection go first. Not thread-safe; health_check and clock must outlive it.
class BacklogGate {
 public:
  // health_check_interval = update.health_check_interval_s (> 0);
  // backlog_wait_max = update.backlog_wait_max_s (> 0).
  BacklogGate(HealthCheck& health_check, const Clock& clock,
              std::chrono::seconds health_check_interval, std::chrono::seconds backlog_wait_max);

  // Reads the probe once and decides. It does not read it when the application
  // is stopped because no installed version is compatible. Never fails: a
  // probe that cannot be used does not hold a download.
  [[nodiscard]] BacklogDecision evaluate(bool application_stopped_incompatible);

 private:
  [[nodiscard]] BacklogDecision decide(const health::ProbeData& probe) const;
  [[nodiscard]] bool note_link(const std::optional<health::LinkStatus>& link);

  HealthCheck* health_check_;
  const Clock* clock_;
  std::chrono::seconds health_check_interval_;
  std::chrono::seconds backlog_wait_max_;
  std::optional<health::LinkStatus> last_link_;  // for reconnect_seen only
};

}  // namespace phm::runtime::update
