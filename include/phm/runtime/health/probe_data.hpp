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

enum class ModelLoadResult : std::uint8_t {
  ok,           // "ok"
  unsupported,  // "unsupported"
  other,        // any other text: a value this reader does not know
};

// The application's latest attempt to load a model.
struct ModelLoadReport {
  Version version;                           // the version `current` named at that time
  std::optional<std::string> artifact_id{};  // of the model it tried; missing in older producers
  ModelLoadResult result = ModelLoadResult::ok;
  std::string result_text{};            // "result" as written
  std::optional<std::string> reason{};  // "operator_set", "format_version", "tensor_spec", ...
  WallTime at{};                        // when the attempt finished

  friend bool operator==(const ModelLoadReport&, const ModelLoadReport&) = default;
};

enum class QueueWriteResult : std::uint8_t { ok, full, failed };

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
  std::optional<ModelLoadReport> model_load{};  // Empty when no attempt is reported.
  // Reader observations for malformed evidence, independent of the other probe fields.
  bool malformed_inference_skip = false;
  bool malformed_queue_evidence = false;

  friend bool operator==(const ProbeData&, const ProbeData&) = default;
};
// NOLINTEND(readability-redundant-member-init)

// Accepts version 1 and newer versions, ignoring unknown fields. Returns
// unsupported_format below 1, or parse_failed for invalid input, including
// files larger than kMaxProbeFileBytes. Malformed skip and queue evidence
// is signaled in the returned snapshot so other checks can still use it.
[[nodiscard]] Expected<ProbeData> parse_probe_data(std::string_view json_text);

}  // namespace phm::runtime::health
