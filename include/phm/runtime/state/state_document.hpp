// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/clock.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/state/result_record.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::state {

// The format_version this code writes for a new file.
inline constexpr std::int64_t kStateFormatVersion = 1;

enum class ChannelState : std::uint8_t { downloading, verifying, switching, trial, confirmed };

// "downloading", "verifying", "switching", "trial", "confirmed".
[[nodiscard]] std::string_view to_string(ChannelState state);
[[nodiscard]] std::optional<ChannelState> parse_channel_state(std::string_view text);

// Members this code does not know: member name -> the value as compact JSON text.
// Numbers use the JSON parser's integer range and floating-point precision.
using UnknownMembers = std::map<std::string, std::string, std::less<>>;

// Boot-chain data is interpreted by the image handler for this specific attempt.
struct ImageActivationEvidence {
  UnknownMembers members;

  friend bool operator==(const ImageActivationEvidence&, const ImageActivationEvidence&) = default;
};

struct ImageTrialBoot {
  std::string os_boot_id;
  std::uint64_t first_revision = 0;
  std::uint64_t last_revision = 0;  // Inclusive, including a single-revision range.
  UnknownMembers unknown;

  friend bool operator==(const ImageTrialBoot&, const ImageTrialBoot&) = default;
};

struct ImageSwitchingSend {
  std::uint64_t revision = 0;
  std::string os_boot_id;
  WallTime at;
  UnknownMembers unknown;

  friend bool operator==(const ImageSwitchingSend&, const ImageSwitchingSend&) = default;
};

struct ImageTrialAck {
  std::uint64_t revision = 0;
  std::string os_boot_id;
  WallTime at;
  bool clock_synced_at_ack = false;
  UnknownMembers unknown;

  friend bool operator==(const ImageTrialAck&, const ImageTrialAck&) = default;
};

struct ImageSyncedObservation {
  std::string os_boot_id;
  WallTime at;
  UnknownMembers unknown;

  friend bool operator==(const ImageSyncedObservation&, const ImageSyncedObservation&) = default;
};

struct ImageAttempt {
  std::string channel;
  std::string artifact_id;
  Version version;
  std::uint64_t switching_revision = 0;
  std::string source_os_boot_id;
  std::optional<std::string> original_slot;
  std::optional<std::string> target_slot;
  std::optional<ImageActivationEvidence> activation_evidence;
  // Ordered verified boots of the target slot. The first range identifies trial entry.
  std::vector<ImageTrialBoot> trial_boots;
  std::optional<ImageSwitchingSend> first_switching_send;
  std::optional<ImageTrialAck> first_new_slot_heartbeat_ack;
  std::optional<ImageSyncedObservation> first_synced_observation;
  bool timed_out_mark_pending = false;
  UnknownMembers unknown;

  friend bool operator==(const ImageAttempt&, const ImageAttempt&) = default;
};

struct ImageRollbackIntent {
  std::string channel;
  std::string artifact_id;
  Version version;
  std::string booted_slot;
  std::string safe_slot;
  Version safe_version;
  std::optional<std::string> safe_artifact_id;
  std::string initiating_os_boot_id;
  ResultCode code = ResultCode::rolled_back;
  std::optional<std::string> detail;
  UnknownMembers unknown;

  friend bool operator==(const ImageRollbackIntent&, const ImageRollbackIntent&) = default;
};

// A rollback of an application or model channel, recorded before `current` changes.
struct DirectoryRollback {
  std::string name;  // The package to return to.
  Version version;
  ResultCode code = ResultCode::rolled_back_health;
  UnknownMembers unknown;

  friend bool operator==(const DirectoryRollback&, const DirectoryRollback&) = default;
};

struct ChannelRecord {
  ChannelKind kind = ChannelKind::model;
  ChannelState state = ChannelState::confirmed;
  std::optional<Version> current;
  std::optional<std::string> current_artifact_id;
  std::optional<Version> safe;
  std::optional<std::string> safe_artifact_id;
  std::optional<Version> target;  // set from downloading through switching
  std::optional<std::string> target_artifact_id;
  std::optional<WallTime> trial_started_at;  // recorded once the clock is synced
  std::optional<WallTime> applied_at;        // when applied was recorded for current
  std::uint32_t failure_count = 0;
  bool boot_health_passed = false;  // a health check passed in this boot
  std::optional<Version> version_floor;
  // Image channel only (written only on the image channel's record):
  std::optional<std::string> awaiting_boot_slot;  // Target slot name
  std::optional<std::string> awaiting_boot_id;    // Boot ID when the marker was written
  std::optional<WallTime> awaiting_marked_at;
  // Legacy timing scalars remain readable and do not establish attempt identity.
  std::optional<std::uint64_t> switching_revision;
  std::optional<WallTime> switching_reported_at;
  std::optional<std::uint64_t> new_slot_revision;
  std::optional<WallTime> new_slot_acknowledged_at;
  bool new_slot_ack_awaiting_sync = false;
  bool timed_out_mark_pending = false;
  UnknownMembers unknown;

  // Application and model channels only. Versions compare only within one release
  // name. A name is empty for a shipped package.
  std::optional<std::string> current_name;
  std::optional<std::string> safe_name;
  std::optional<std::string> target_name;
  std::optional<DirectoryRollback> pending_rollback;
  // The application has not been restarted or told since `current` changed.
  bool restart_pending = false;
  // The artifact ID of each installed package, by package directory name. An
  // entry can outlive its package.
  std::map<std::string, std::string, std::less<>> package_artifact_ids;
  // Why the application may not start with the current package; already reported.
  std::optional<ResultCode> start_refused;

  std::optional<ImageAttempt> image_attempt;
  std::optional<ImageRollbackIntent> image_rollback_intent;

  friend bool operator==(const ChannelRecord&, const ChannelRecord&) = default;
};

struct BlocklistEntry {
  std::string channel;
  std::string artifact_id;
  Version version;
  std::string code;  // a result code string, or "frozen"
  // Explicit default supports partial aggregate initialization.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  WallTime at{};

  friend bool operator==(const BlocklistEntry&, const BlocklistEntry&) = default;
};

struct DeviceHealth {
  std::optional<bool> healthy;     // empty until the first health check
  std::vector<std::string> unmet;  // condition names, e.g. "plausible_outputs"
  std::uint32_t recovery_attempts = 0;
  UnknownMembers unknown;
  // Empty until a judged check accepts a producer counter.
  // NOLINTNEXTLINE(readability-redundant-member-init) - preserve partial aggregate initialization.
  std::optional<std::uint64_t> last_observed_queue_write_failures_total{};

  friend bool operator==(const DeviceHealth&, const DeviceHealth&) = default;
};

struct StateDocument {
  std::int64_t format_version = kStateFormatVersion;  // a higher value read from a file is kept
  std::uint64_t revision = 0;                         // set by StateStore on every write
  std::optional<WallTime> written_at;                 // set by StateStore on every write
  std::map<std::string, ChannelRecord, std::less<>> channels;  // key: configured channel name
  std::vector<ResultRecord> unacknowledged_results;
  std::uint64_t next_result_id = 1;
  std::uint64_t acknowledged_result_id = 0;
  std::vector<BlocklistEntry> blocklist;
  DeviceHealth health;
  std::map<std::string, std::optional<Version>, std::less<>> last_all_safe;
  // The release names of the directory packages in last_all_safe, where known.
  std::map<std::string, std::string, std::less<>> last_all_safe_names;
  UnknownMembers unknown;

  friend bool operator==(const StateDocument&, const StateDocument&) = default;
};

// UTF-8 JSON, two-space indent, trailing newline; known members first, then unknown
// members by name.
[[nodiscard]] std::string encode_state_document(const StateDocument& document);

// Errors: parse_failed (not JSON, a required member missing, a wrong type, an
// unknown state string, a bad version or time), unsupported_format
// (format_version missing, not an integer, or below 1).
[[nodiscard]] Expected<StateDocument> decode_state_document(std::string_view json);

// The read-only shipped versions file.
struct ShippedVersions {
  std::int64_t format_version = 1;
  std::map<std::string, std::optional<Version>, std::less<>> channels;  // null: shipped empty

  friend bool operator==(const ShippedVersions&, const ShippedVersions&) = default;
};

// Errors: parse_failed, unsupported_format (format_version missing or below 1).
[[nodiscard]] Expected<ShippedVersions> decode_shipped_versions(std::string_view json);

}  // namespace phm::runtime::state
