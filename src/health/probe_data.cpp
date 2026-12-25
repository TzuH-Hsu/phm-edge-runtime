// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include <phm/runtime/health/probe_data.hpp>
#include <string>
#include <utility>

#include "wall_time_json.hpp"

namespace phm::runtime::health {
namespace {

using Json = nlohmann::json;

// Carry the field name back to the parser boundary without losing nested context.
struct InvalidMember {
  std::string_view name;
};

const Json* member(const Json& object, std::string_view key) {
  const auto found = object.find(key);
  return found == object.end() ? nullptr : &*found;
}

template <typename T>
T checked(std::optional<T> result, std::string_view key) {
  if (!result) {
    throw InvalidMember{key};
  }
  return std::move(*result);
}

// `name` is the member in an error message; it defaults to `key`.
template <typename T, typename Read>
std::optional<T> read_optional(const Json& object, std::string_view key, Read read,
                               std::string_view name = {}) {
  const auto* value = member(object, key);
  if (value == nullptr || value->is_null()) {
    return std::nullopt;
  }
  return checked<T>(read(*value), name.empty() ? key : name);
}

std::optional<bool> read_boolean(const Json& value) {
  if (!value.is_boolean()) {
    return std::nullopt;
  }
  return value.get<bool>();
}

std::optional<std::uint64_t> read_count(const Json& value) {
  if (value.is_number_unsigned()) {
    return value.get<std::uint64_t>();
  }
  if (value.is_number_integer() && value.get<std::int64_t>() >= 0) {
    return static_cast<std::uint64_t>(value.get<std::int64_t>());
  }
  return std::nullopt;
}

std::optional<double> read_number(const Json& value) {
  if (!value.is_number()) {
    return std::nullopt;
  }
  const auto number = value.get<double>();
  return std::isfinite(number) ? std::optional{number} : std::nullopt;
}

std::optional<Version> read_version(const Json& value) {
  if (const auto* text = value.get_ptr<const std::string*>(); text != nullptr) {
    return Version::parse(*text);
  }
  return std::nullopt;
}

std::optional<std::string> read_nonempty_string(const Json& value) {
  if (const auto* text = value.get_ptr<const std::string*>(); text != nullptr && !text->empty()) {
    return *text;
  }
  return std::nullopt;
}

std::optional<RunningVersions> read_running(const Json& value) {
  if (!value.is_object()) {
    return std::nullopt;
  }
  return RunningVersions{
      .application_version = read_optional<Version>(value, "application_version", read_version),
      .model_version = read_optional<Version>(value, "model_version", read_version),
      .model_artifact_id =
          read_optional<std::string>(value, "model_artifact_id", read_nonempty_string)};
}

std::optional<std::chrono::duration<double>> read_duration(const Json& value) {
  const auto seconds = read_number(value);
  if (!seconds || *seconds <= 0.0) {
    return std::nullopt;
  }
  return std::chrono::duration<double>{*seconds};
}

std::optional<double> read_bound(const Json& object, std::string_view key) {
  const auto* value = member(object, key);
  if (value == nullptr) {
    throw InvalidMember{key};
  }
  if (value->is_null()) {
    return std::nullopt;
  }
  return checked(read_number(*value), key);
}

std::optional<OutputRange> read_output_range(const Json& value) {
  if (!value.is_object()) {
    return std::nullopt;
  }
  const auto min = read_bound(value, "min");
  const auto max = read_bound(value, "max");
  if (min && max && *min >= *max) {
    return std::nullopt;
  }
  return OutputRange{.min = min, .max = max};
}

std::optional<ModelTiming> read_model(const Json& value) {
  if (!value.is_object()) {
    return std::nullopt;
  }
  return ModelTiming{
      .window =
          checked(read_optional<std::chrono::duration<double>>(value, "window_s", read_duration),
                  "window_s"),
      .stride =
          checked(read_optional<std::chrono::duration<double>>(value, "stride_s", read_duration),
                  "stride_s"),
      .output_range = read_optional<OutputRange>(value, "output_range", read_output_range)};
}

std::optional<SensorQuality> read_quality(const Json& value) {
  if (value == "stale") {
    return SensorQuality::stale;
  }
  if (value == "timeout") {
    return SensorQuality::timeout;
  }
  if (value == "crc_error") {
    return SensorQuality::crc_error;
  }
  if (value == "out_of_range") {
    return SensorQuality::out_of_range;
  }
  return std::nullopt;
}

std::optional<InferenceSkip> read_skip(const Json& value) {
  const auto* reason = member(value, "reason");
  if (reason == nullptr || *reason != "skip_inference") {
    return std::nullopt;
  }
  return InferenceSkip{
      .quality = checked(read_optional<SensorQuality>(value, "quality", read_quality), "quality"),
      .at = checked(read_optional<WallTime>(value, "at", read_json_wall_time), "at")};
}

std::optional<std::string> read_text(const Json& value) {
  const auto* text = value.get_ptr<const std::string*>();
  return text == nullptr ? std::nullopt : std::optional{*text};
}

ModelLoadResult to_load_result(std::string_view text) {
  if (text == "ok") {
    return ModelLoadResult::ok;
  }
  return text == "unsupported" ? ModelLoadResult::unsupported : ModelLoadResult::other;
}

template <typename T, typename Read>
T read_required(const Json& object, std::string_view key, Read read, std::string_view name) {
  return checked(read_optional<T>(object, key, read, name), name);
}

std::optional<ModelLoadReport> read_model_load(const Json& value) {
  if (!value.is_object()) {
    return std::nullopt;
  }
  auto text = read_required<std::string>(value, "result", read_text, "model_load.result");
  const auto result = to_load_result(text);
  return ModelLoadReport{
      .version = read_required<Version>(value, "version", read_version, "model_load.version"),
      .artifact_id = read_optional<std::string>(value, "artifact_id", read_nonempty_string,
                                                "model_load.artifact_id"),
      .result = result,
      .result_text = std::move(text),
      .reason = read_optional<std::string>(value, "reason", read_text, "model_load.reason"),
      .at = read_required<WallTime>(value, "at", read_json_wall_time, "model_load.at")};
}

std::optional<QueueWriteResult> read_queue_result(const Json& value) {
  if (value == "ok") {
    return QueueWriteResult::ok;
  }
  if (value == "full") {
    return QueueWriteResult::full;
  }
  if (value == "failed") {
    return QueueWriteResult::failed;
  }
  return std::nullopt;
}

std::optional<InferenceOutput> read_output(const Json& value) {
  if (!value.is_array() || value.empty()) {
    return std::nullopt;
  }
  InferenceOutput output;
  output.reserve(value.size());
  for (const auto& component : value) {
    output.emplace_back(component.is_null()
                            ? std::nullopt
                            : std::optional{checked(read_number(component), "recent_outputs")});
  }
  return output;
}

std::optional<std::vector<InferenceOutput>> read_outputs(const Json& value) {
  if (!value.is_array()) {
    return std::nullopt;
  }
  std::vector<InferenceOutput> outputs;
  outputs.reserve(value.size());
  for (const auto& row : value) {
    outputs.push_back(checked(read_output(row), "recent_outputs"));
  }
  return outputs;
}

std::int64_t format_version(const Json& object) {
  const auto* value = member(object, "format_version");
  if (value == nullptr || !value->is_number_integer() ||
      (value->is_number_unsigned() &&
       value->get<std::uint64_t>() > std::numeric_limits<std::int64_t>::max())) {
    throw InvalidMember{"format_version"};
  }
  return value->get<std::int64_t>();
}

void read_skip_evidence(const Json& value, ProbeData& probe) {
  try {
    probe.inference_skip = read_optional<InferenceSkip>(value, "inference_skip", read_skip);
  } catch (const InvalidMember&) {
    probe.malformed_inference_skip = true;
  }
}

void read_queue_evidence(const Json& value, ProbeData& probe) {
  try {
    probe.last_queue_write_failure_at =
        read_optional<WallTime>(value, "last_queue_write_failure_at", read_json_wall_time);
    probe.last_queue_write_result =
        read_optional<QueueWriteResult>(value, "last_queue_write_result", read_queue_result);
    probe.queue_write_failures_total =
        read_optional<std::uint64_t>(value, "queue_write_failures_total", read_count);
  } catch (const InvalidMember&) {
    probe.malformed_queue_evidence = true;
  }
}

ProbeData read_probe_members(const Json& value, std::int64_t version) {
  ProbeData probe{
      .format_version = version,
      .written_at = read_optional<WallTime>(value, "written_at", read_json_wall_time),
      .clock_synced = read_optional<bool>(value, "clock_synced", read_boolean).value_or(false),
      .sampling_active =
          read_optional<bool>(value, "sampling_active", read_boolean).value_or(false),
      .inference_suspended =
          read_optional<bool>(value, "inference_suspended", read_boolean).value_or(false),
      .running = read_optional<RunningVersions>(value, "running", read_running)
                     .value_or(RunningVersions{}),
      .model = read_optional<ModelTiming>(value, "model", read_model),
      .last_reading_at = read_optional<WallTime>(value, "last_reading_at", read_json_wall_time),
      .last_feature_at = read_optional<WallTime>(value, "last_feature_at", read_json_wall_time),
      .last_inference_at = read_optional<WallTime>(value, "last_inference_at", read_json_wall_time),
      .recent_outputs =
          read_optional<std::vector<InferenceOutput>>(value, "recent_outputs", read_outputs)
              .value_or(std::vector<InferenceOutput>{}),
      .last_binding_switch_at =
          read_optional<WallTime>(value, "last_binding_switch_at", read_json_wall_time),
      .sampling_started = read_optional<bool>(value, "sampling_started", read_boolean),
      .sampling_stopped = read_optional<bool>(value, "sampling_stopped", read_boolean),
      .consecutive_zero_outputs =
          read_optional<std::uint64_t>(value, "consecutive_zero_outputs", read_count),
      .model_load = read_optional<ModelLoadReport>(value, "model_load", read_model_load),
  };
  read_skip_evidence(value, probe);
  read_queue_evidence(value, probe);
  return probe;
}

}  // namespace

Expected<ProbeData> parse_probe_data(std::string_view json_text) try {
  if (json_text.size() > kMaxProbeFileBytes) {
    return make_error(Errc::parse_failed, "probe exceeds size limit");
  }
  if (json_text.find('\0') != std::string_view::npos) {
    return make_error(Errc::parse_failed, "probe JSON contains a null byte");
  }
  const auto object = Json::parse(json_text, nullptr, false);
  if (!object.is_object()) {
    return make_error(Errc::parse_failed, "probe must be a JSON object");
  }
  const auto version = format_version(object);
  if (version < kProbeFormatVersion) {
    return make_error(Errc::unsupported_format, "probe format_version must be at least 1");
  }
  return read_probe_members(object, version);
} catch (const InvalidMember& error) {
  return make_error(Errc::parse_failed, "invalid probe member " + std::string{error.name});
} catch (const Json::exception&) {
  return make_error(Errc::parse_failed, "invalid probe JSON");
}

}  // namespace phm::runtime::health
