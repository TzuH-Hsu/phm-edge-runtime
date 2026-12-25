// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::health {

inline constexpr std::int64_t kProbeFormatVersion = 1;
inline constexpr std::size_t kMaxProbeFileBytes = 1'048'576;

// Explicit defaults allow partial aggregate initialization.
// NOLINTBEGIN(readability-redundant-member-init)
struct RunningVersions {
  std::optional<Version> application_version{};
  std::optional<Version> model_version{};
  std::optional<std::string> model_artifact_id{};

  friend bool operator==(const RunningVersions&, const RunningVersions&) = default;
};

struct OutputRange {
  // A missing limit is open on that side.
  std::optional<double> min{};
  std::optional<double> max{};

  friend bool operator==(const OutputRange&, const OutputRange&) = default;
};

struct ModelTiming {
  std::chrono::duration<double> window{};
  std::chrono::duration<double> stride{};
  std::optional<OutputRange> output_range{};  // Missing when the probe does not declare a range.

  friend bool operator==(const ModelTiming&, const ModelTiming&) = default;
};

enum class SensorQuality : std::uint8_t { stale, timeout, crc_error, out_of_range };

// An actual skipped inference cycle due to an insufficient valid input.
struct InferenceSkip {
  SensorQuality quality;
  WallTime at;

  friend bool operator==(const InferenceSkip&, const InferenceSkip&) = default;
};

enum class QueueWriteResult : std::uint8_t { ok, full, failed };

// The application's connection to the server.
struct LinkStatus {
  bool up = false;
  std::optional<WallTime> up_since{};  // Start of the current up period.

  friend bool operator==(const LinkStatus&, const LinkStatus&) = default;
};

struct UploadBacklog {
  // When the oldest upload that the server has not acknowledged was queued;
  // empty when nothing is pending.
  std::optional<WallTime> oldest_pending_queued_at{};

  friend bool operator==(const UploadBacklog&, const UploadBacklog&) = default;
};

// A missing element represents NaN or infinity (null in the file).
using InferenceOutput = std::vector<std::optional<double>>;

struct ProbeData {
  std::int64_t format_version = kProbeFormatVersion;
  std::optional<WallTime> written_at{};
  bool clock_synced = false;
  bool sampling_active = false;
  bool inference_suspended = false;  // Legacy producer field.
  RunningVersions running{};
  std::optional<ModelTiming> model{};  // Empty when no model is active.
  std::optional<WallTime> last_reading_at{};
  std::optional<WallTime> last_feature_at{};
  std::optional<WallTime> last_inference_at{};
  std::vector<InferenceOutput> recent_outputs{};  // Oldest first.
  std::optional<WallTime> last_queue_write_failure_at{};
  std::optional<WallTime> last_binding_switch_at{};
  std::optional<bool> sampling_started{};
  std::optional<bool> sampling_stopped{};
  std::optional<InferenceSkip> inference_skip{};
  std::optional<std::uint64_t> consecutive_zero_outputs{};
  std::optional<QueueWriteResult> last_queue_write_result{};
  std::optional<std::uint64_t> queue_write_failures_total{};
  std::optional<LinkStatus> link{};               // Empty also when it is malformed.
  std::optional<UploadBacklog> upload_backlog{};  // Empty also when it is malformed.
  // Reader observations for malformed evidence, independent of the other probe fields.
  bool malformed_inference_skip = false;
  bool malformed_queue_evidence = false;

  friend bool operator==(const ProbeData&, const ProbeData&) = default;
};
// NOLINTEND(readability-redundant-member-init)

// Accepts version 1 and newer versions, ignoring unknown fields. Returns
// unsupported_format below 1, or parse_failed for invalid input, including
// files larger than kMaxProbeFileBytes. Malformed skip and queue evidence
// is signaled in the returned snapshot, and a malformed link or upload backlog
// is left out, so other checks can still use it.
[[nodiscard]] Expected<ProbeData> parse_probe_data(std::string_view json_text);

}  // namespace phm::runtime::health
