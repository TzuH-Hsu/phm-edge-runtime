// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <phm/runtime/package_ref.hpp>
#include <phm/runtime/state/state_document.hpp>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace phm::runtime::state {
namespace {

using Json = nlohmann::json;
using OrderedJson = nlohmann::ordered_json;

constexpr std::array kStates{
    std::pair{ChannelState::downloading, std::string_view{"downloading"}},
    std::pair{ChannelState::verifying, std::string_view{"verifying"}},
    std::pair{ChannelState::switching, std::string_view{"switching"}},
    std::pair{ChannelState::trial, std::string_view{"trial"}},
    std::pair{ChannelState::confirmed, std::string_view{"confirmed"}},
};

template <typename Record, typename Field>
void channel_fields(Record& record, Field& field) {
  field("kind", record.kind, true);
  field("state", record.state, true);
  field("current", record.current);
  field("current_artifact_id", record.current_artifact_id);
  field("safe", record.safe);
  field("safe_artifact_id", record.safe_artifact_id);
  field("target", record.target);
  field("target_artifact_id", record.target_artifact_id);
  field("trial_started_at", record.trial_started_at);
  field("applied_at", record.applied_at);
  field("failure_count", record.failure_count);
  field("boot_health_passed", record.boot_health_passed);
  field("version_floor", record.version_floor);
}

template <typename Record, typename Field>
void image_fields(Record& record, Field& field) {
  field("awaiting_boot_slot", record.awaiting_boot_slot);
  field("awaiting_boot_id", record.awaiting_boot_id);
  field("awaiting_marked_at", record.awaiting_marked_at);
  field("switching_revision", record.switching_revision);
  field("switching_reported_at", record.switching_reported_at);
  field("new_slot_revision", record.new_slot_revision);
  field("new_slot_acknowledged_at", record.new_slot_acknowledged_at);
  field("new_slot_ack_awaiting_sync", record.new_slot_ack_awaiting_sync);
  field("timed_out_mark_pending", record.timed_out_mark_pending);
}

template <typename Record, typename Field>
void image_record_fields(Record& record, Field& field) {
  field("image_attempt", record.image_attempt);
  field("image_rollback_intent", record.image_rollback_intent);
}

template <typename Record, typename Field>
void directory_fields(Record& record, Field& field) {
  field("current_name", record.current_name);
  field("safe_name", record.safe_name);
  field("target_name", record.target_name);
  field("pending_rollback", record.pending_rollback);
  field("package_artifact_ids", record.package_artifact_ids);
  field("restart_pending", record.restart_pending);
  field("start_refused", record.start_refused);
}

template <typename Record, typename Field>
void directory_rollback_fields(Record& record, Field& field) {
  field("name", record.name, true);
  field("version", record.version, true);
  field("code", record.code, true);
}

template <typename Record, typename Field>
void image_attempt_fields(Record& record, Field& field) {
  field("channel", record.channel, true);
  field("artifact_id", record.artifact_id, true);
  field("version", record.version, true);
  field("switching_revision", record.switching_revision, true);
  field("source_os_boot_id", record.source_os_boot_id, true);
  field("original_slot", record.original_slot);
  field("target_slot", record.target_slot);
  field("activation_evidence", record.activation_evidence);
  field("trial_boots", record.trial_boots);
  field("first_switching_send", record.first_switching_send);
  field("first_new_slot_heartbeat_ack", record.first_new_slot_heartbeat_ack);
  field("first_synced_observation", record.first_synced_observation);
  field("timed_out_mark_pending", record.timed_out_mark_pending);
}

template <typename Record, typename Field>
void rollback_intent_fields(Record& record, Field& field) {
  field("channel", record.channel, true);
  field("artifact_id", record.artifact_id, true);
  field("version", record.version, true);
  field("booted_slot", record.booted_slot, true);
  field("safe_slot", record.safe_slot, true);
  field("safe_version", record.safe_version, true);
  field("safe_artifact_id", record.safe_artifact_id);
  field("initiating_os_boot_id", record.initiating_os_boot_id, true);
  field("code", record.code, true);
  field("detail", record.detail);
}

template <typename Record, typename Field>
void trial_boot_fields(Record& record, Field& field) {
  field("os_boot_id", record.os_boot_id, true);
  field("first_revision", record.first_revision, true);
  field("last_revision", record.last_revision, true);
}

template <typename Record, typename Field>
void synced_observation_fields(Record& record, Field& field) {
  field("os_boot_id", record.os_boot_id, true);
  field("at", record.at, true);
}

template <typename Record, typename Field>
void switching_send_fields(Record& record, Field& field) {
  field("revision", record.revision, true);
  synced_observation_fields(record, field);
}

template <typename Record, typename Field>
void trial_ack_fields(Record& record, Field& field) {
  switching_send_fields(record, field);
  field("clock_synced_at_ack", record.clock_synced_at_ack, true);
}

template <typename Record, typename Field>
void result_fields(Record& record, Field& field) {
  field("id", record.id, true);
  field("channel", record.channel, true);
  field("artifact_id", record.artifact_id, true);
  field("version", record.version, true);
  field("code", record.code, true);
  field("detail", record.detail);
  field("at", record.at, true);
}

template <typename Record, typename Field>
void blocklist_fields(Record& record, Field& field) {
  field("channel", record.channel, true);
  field("artifact_id", record.artifact_id, true);
  field("version", record.version, true);
  field("code", record.code, true);
  field("at", record.at, true);
}

template <typename Record, typename Field>
void health_fields(Record& record, Field& field) {
  field("healthy", record.healthy);
  field("unmet", record.unmet);
  field("recovery_attempts", record.recovery_attempts);
  field("last_observed_queue_write_failures_total",
        record.last_observed_queue_write_failures_total);
}

template <typename Record, typename Field>
void document_fields(Record& record, Field& field) {
  field("revision", record.revision, true);
  field("written_at", record.written_at);
  field("channels", record.channels, true);
  field("unacknowledged_results", record.unacknowledged_results);
  field("next_result_id", record.next_result_id);
  field("acknowledged_result_id", record.acknowledged_result_id);
  field("blocklist", record.blocklist);
  field("health", record.health);
  field("last_all_safe", record.last_all_safe);
  field("last_all_safe_names", record.last_all_safe_names);
}

template <typename JsonType = Json>
JsonType parse_json(std::string_view text) {
  // A raw NUL is invalid, but the JSON parser interprets it as end of input.
  return text.find('\0') == std::string_view::npos ? JsonType::parse(text, nullptr, false)
                                                   : JsonType(JsonType::value_t::discarded);
}

template <std::integral T>
bool read_value(const Json& value, T& output) {
  if (value.is_number_unsigned()) {
    const auto number = value.get<std::uint64_t>();
    if (number <= static_cast<std::uint64_t>(std::numeric_limits<T>::max())) {
      output = static_cast<T>(number);
      return true;
    }
  } else if (value.is_number_integer() && value.get<std::int64_t>() == 0) {
    // The signed JSON spelling -0 still represents zero.
    output = 0;
    return true;
  }
  return false;
}

bool read_value(const Json& value, bool& output) {
  if (!value.is_boolean()) {
    return false;
  }
  output = value.get<bool>();
  return true;
}

bool read_value(const Json& value, std::string& output) {
  if (!value.is_string()) {
    return false;
  }
  output = value.get<std::string>();
  return true;
}

template <typename T>
bool read_string_value(const Json& value, T& output, std::optional<T> (*parse)(std::string_view)) {
  const auto* text = value.get_ptr<const std::string*>();
  if (text == nullptr) {
    return false;
  }
  const auto parsed = parse(*text);
  if (!parsed) {
    return false;
  }
  output = *parsed;
  return true;
}

bool read_value(const Json& value, ChannelKind& output) {
  return read_string_value(value, output, parse_channel_kind);
}

bool read_value(const Json& value, ChannelState& output) {
  return read_string_value(value, output, parse_channel_state);
}

bool read_value(const Json& value, Version& output) {
  return read_string_value(value, output, Version::parse);
}

bool read_value(const Json& value, WallTime& output) {
  return read_string_value(value, output, parse_wall_time);
}

bool read_value(const Json& value, ResultCode& output) {
  return read_string_value(value, output, parse_result_code);
}

bool read_value(const Json& value, ImageActivationEvidence& output);
bool read_value(const Json& value, ImageAttempt& output);
bool read_value(const Json& value, DirectoryRollback& output);
bool read_value(const Json& value, ImageRollbackIntent& output);
bool read_value(const Json& value, ImageTrialBoot& output);
bool read_value(const Json& value, ImageSwitchingSend& output);
bool read_value(const Json& value, ImageTrialAck& output);
bool read_value(const Json& value, ImageSyncedObservation& output);

template <typename T>
bool read_value(const Json& value, std::optional<T>& output) {
  if (value.is_null()) {
    output.reset();
    return true;
  }
  T item{};
  if (!read_value(value, item)) {
    return false;
  }
  output = std::move(item);
  return true;
}

bool read_value(const Json& value, ChannelRecord& output);
bool read_value(const Json& value, ResultRecord& output);
bool read_value(const Json& value, BlocklistEntry& output);
bool read_value(const Json& value, DeviceHealth& output);

template <typename T>
bool read_value(const Json& value, std::vector<T>& output) {
  if (!value.is_array()) {
    return false;
  }
  output.reserve(value.size());
  for (const auto& item : value) {
    T decoded{};
    if (!read_value(item, decoded)) {
      return false;
    }
    output.push_back(std::move(decoded));
  }
  return true;
}

template <typename T>
bool read_value(const Json& value, std::map<std::string, T, std::less<>>& output) {
  if (!value.is_object()) {
    return false;
  }
  for (const auto& [key, item] : value.items()) {
    T decoded{};
    if (!read_value(item, decoded)) {
      return false;
    }
    output.emplace(key, std::move(decoded));
  }
  return true;
}

class ObjectReader {
 public:
  explicit ObjectReader(const Json& object) : object_(&object) {}

  template <typename T>
  void operator()(std::string_view key, T& value, bool required = false) {
    ignore(key);
    if (!invalid_.empty()) {
      return;
    }
    const auto it = object_->find(key);
    const bool valid = it == object_->end() ? !required : read_value(*it, value);
    if (!valid) {
      invalid_ = key;
    }
  }

  void ignore(std::string_view key) { known_.insert(key); }

  [[nodiscard]] bool valid() const { return object_->is_object() && invalid_.empty(); }
  [[nodiscard]] std::string_view invalid_field() const { return invalid_; }

  [[nodiscard]] UnknownMembers unknown() const {
    UnknownMembers result;
    for (const auto& [key, value] : object_->items()) {
      if (!known_.contains(key)) {
        result.emplace(key, value.dump());
      }
    }
    return result;
  }

 private:
  const Json* object_;
  std::set<std::string_view> known_;
  std::string_view invalid_;
};

template <typename Record, typename Fields>
bool read_record(const Json& value, Record& output, Fields fields) {
  // The field visitor mutates the reader through its dependent call.
  // NOLINTNEXTLINE(misc-const-correctness)
  ObjectReader reader(value);
  fields(output, reader);
  if (!reader.valid()) {
    return false;
  }
  output.unknown = reader.unknown();
  return true;
}

bool read_value(const Json& value, ImageActivationEvidence& output) {
  const ObjectReader reader(value);
  if (!reader.valid()) {
    return false;
  }
  output.members = reader.unknown();
  return true;
}

bool read_value(const Json& value, ImageAttempt& output) {
  return read_record(value, output, image_attempt_fields<ImageAttempt, ObjectReader>);
}

bool read_value(const Json& value, ImageRollbackIntent& output) {
  return read_record(value, output, rollback_intent_fields<ImageRollbackIntent, ObjectReader>);
}

bool read_value(const Json& value, DirectoryRollback& output) {
  return read_record(value, output, directory_rollback_fields<DirectoryRollback, ObjectReader>);
}

bool read_value(const Json& value, ImageTrialBoot& output) {
  return read_record(value, output, trial_boot_fields<ImageTrialBoot, ObjectReader>);
}

bool read_value(const Json& value, ImageSwitchingSend& output) {
  return read_record(value, output, switching_send_fields<ImageSwitchingSend, ObjectReader>);
}

bool read_value(const Json& value, ImageTrialAck& output) {
  return read_record(value, output, trial_ack_fields<ImageTrialAck, ObjectReader>);
}

bool read_value(const Json& value, ImageSyncedObservation& output) {
  return read_record(value, output,
                     synced_observation_fields<ImageSyncedObservation, ObjectReader>);
}

bool read_value(const Json& value, ChannelRecord& output) {
  ObjectReader reader(value);
  channel_fields(output, reader);
  directory_fields(output, reader);
  image_fields(output, reader);
  image_record_fields(output, reader);
  if (!reader.valid()) {
    return false;
  }
  output.unknown = reader.unknown();
  return true;
}

bool read_value(const Json& value, ResultRecord& output) {
  ObjectReader reader(value);
  result_fields(output, reader);
  return reader.valid() && output.id != 0;
}

bool read_value(const Json& value, BlocklistEntry& output) {
  ObjectReader reader(value);
  blocklist_fields(output, reader);
  return reader.valid() && (output.code == "frozen" || parse_result_code(output.code));
}

bool read_value(const Json& value, DeviceHealth& output) {
  return read_record(value, output, health_fields<DeviceHealth, ObjectReader>);
}

std::optional<std::int64_t> read_format_version(const Json& object) {
  const auto it = object.find("format_version");
  std::int64_t version = 0;
  if (it == object.end() || !read_value(*it, version) || version < 1) {
    return std::nullopt;
  }
  return version;
}

template <typename T>
OrderedJson write_value(const T& value) {
  return OrderedJson(value);
}

OrderedJson write_value(const Version& value) { return value.to_string(); }
OrderedJson write_value(WallTime value) { return format_wall_time(value); }
OrderedJson write_value(ChannelKind value) { return to_string(value); }
OrderedJson write_value(ChannelState value) { return to_string(value); }
OrderedJson write_value(ResultCode value) { return to_string(value); }

OrderedJson write_value(const ImageActivationEvidence& value);
OrderedJson write_value(const ImageAttempt& value);
OrderedJson write_value(const ImageRollbackIntent& value);
OrderedJson write_value(const DirectoryRollback& value);
OrderedJson write_value(const ImageTrialBoot& value);
OrderedJson write_value(const ImageSwitchingSend& value);
OrderedJson write_value(const ImageTrialAck& value);
OrderedJson write_value(const ImageSyncedObservation& value);

template <typename T>
OrderedJson write_value(const std::optional<T>& value) {
  return value ? write_value(*value) : OrderedJson(nullptr);
}

OrderedJson write_value(const ChannelRecord& value);
OrderedJson write_value(const ResultRecord& value);
OrderedJson write_value(const BlocklistEntry& value);
OrderedJson write_value(const DeviceHealth& value);

template <typename T>
OrderedJson write_value(const std::vector<T>& values) {
  auto array = OrderedJson::array();
  for (const auto& value : values) {
    array.push_back(write_value(value));
  }
  return array;
}

template <typename T>
OrderedJson write_value(const std::map<std::string, T, std::less<>>& values) {
  auto object = OrderedJson::object();
  for (const auto& [name, value] : values) {
    object.emplace(std::string(name), write_value(value));
  }
  return object;
}

auto write_fields(OrderedJson& object) {
  return [&object](std::string_view name, const auto& value, bool /*required*/ = false) {
    object.emplace(std::string(name), write_value(value));
  };
}

void append_unknown(OrderedJson& object, const UnknownMembers& unknown) {
  for (const auto& [name, text] : unknown) {
    auto parsed = parse_json<OrderedJson>(text);
    if (!object.contains(name) && !parsed.is_discarded()) {
      object.emplace(name, std::move(parsed));
    }
  }
}

template <typename Record, typename Fields>
OrderedJson write_record(const Record& value, Fields fields) {
  auto object = OrderedJson::object();
  auto writer = write_fields(object);
  fields(value, writer);
  append_unknown(object, value.unknown);
  return object;
}

OrderedJson write_value(const ImageActivationEvidence& value) {
  auto object = OrderedJson::object();
  for (const auto& [name, text] : value.members) {
    auto parsed = parse_json<OrderedJson>(text);
    if (parsed.is_discarded()) {
      // Fail the store's pre-write decode rather than committing partial evidence.
      return parsed;
    }
    object.emplace(name, std::move(parsed));
  }
  return object;
}

OrderedJson write_value(const ImageAttempt& value) {
  return write_record(value,
                      [](const auto& record, auto& field) { image_attempt_fields(record, field); });
}

OrderedJson write_value(const ImageRollbackIntent& value) {
  return write_record(
      value, [](const auto& record, auto& field) { rollback_intent_fields(record, field); });
}

OrderedJson write_value(const DirectoryRollback& value) {
  return write_record(
      value, [](const auto& record, auto& field) { directory_rollback_fields(record, field); });
}

OrderedJson write_value(const ImageTrialBoot& value) {
  return write_record(value,
                      [](const auto& record, auto& field) { trial_boot_fields(record, field); });
}

OrderedJson write_value(const ImageSwitchingSend& value) {
  return write_record(
      value, [](const auto& record, auto& field) { switching_send_fields(record, field); });
}

OrderedJson write_value(const ImageTrialAck& value) {
  return write_record(value,
                      [](const auto& record, auto& field) { trial_ack_fields(record, field); });
}

OrderedJson write_value(const ImageSyncedObservation& value) {
  return write_record(
      value, [](const auto& record, auto& field) { synced_observation_fields(record, field); });
}

OrderedJson write_value(const ChannelRecord& value) {
  auto object = OrderedJson::object();
  auto fields = write_fields(object);
  channel_fields(value, fields);
  if (value.kind == ChannelKind::image) {
    image_fields(value, fields);
  } else {
    directory_fields(value, fields);
  }
  if (value.kind == ChannelKind::image || value.image_attempt || value.image_rollback_intent) {
    image_record_fields(value, fields);
  }
  append_unknown(object, value.unknown);
  return object;
}

OrderedJson write_value(const ResultRecord& value) {
  auto object = OrderedJson::object();
  auto fields = write_fields(object);
  result_fields(value, fields);
  return object;
}

OrderedJson write_value(const BlocklistEntry& value) {
  auto object = OrderedJson::object();
  auto fields = write_fields(object);
  blocklist_fields(value, fields);
  return object;
}

OrderedJson write_value(const DeviceHealth& value) {
  return write_record(value, [](const auto& record, auto& field) { health_fields(record, field); });
}

bool is_kernel_boot_id(std::string_view id) {
  constexpr std::string_view shape = "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx";
  if (id.size() != shape.size()) {
    return false;
  }
  for (std::size_t i = 0; i < shape.size(); ++i) {
    const char c = id.at(i);
    if (shape.at(i) == '-'
            ? c != '-'
            : std::string_view{"0123456789abcdef"}.find(c) == std::string_view::npos) {
      return false;
    }
  }
  return true;
}

bool is_identity_text(std::string_view text) {
  return !text.empty() && text.find('\0') == std::string_view::npos;
}

bool is_optional_identity_text(const std::optional<std::string>& text) {
  return !text || is_identity_text(*text);
}

bool valid_trial_boots(const ImageAttempt& attempt, std::uint64_t revision) {
  std::uint64_t previous = attempt.switching_revision;
  std::set<std::string_view> boots{attempt.source_os_boot_id};
  for (const auto& boot : attempt.trial_boots) {
    if (!is_kernel_boot_id(boot.os_boot_id) || !boots.insert(boot.os_boot_id).second ||
        boot.first_revision <= previous || boot.last_revision < boot.first_revision ||
        boot.last_revision > revision) {
      return false;
    }
    previous = boot.last_revision;
  }
  return true;
}

bool valid_switching_send(const ImageAttempt& attempt, std::uint64_t revision) {
  if (!attempt.first_switching_send) {
    return true;
  }
  const auto& send = *attempt.first_switching_send;
  return send.os_boot_id == attempt.source_os_boot_id &&
         send.revision >= attempt.switching_revision && send.revision <= revision &&
         (attempt.trial_boots.empty() ||
          send.revision < attempt.trial_boots.front().first_revision);
}

bool valid_trial_timing(const ImageAttempt& attempt) {
  if (!attempt.first_new_slot_heartbeat_ack) {
    return !attempt.first_synced_observation;
  }
  const auto& ack = *attempt.first_new_slot_heartbeat_ack;
  const auto ack_boot =
      std::ranges::find_if(attempt.trial_boots, [&ack](const ImageTrialBoot& boot) {
        return boot.os_boot_id == ack.os_boot_id && ack.revision >= boot.first_revision &&
               ack.revision <= boot.last_revision;
      });
  if (ack_boot == attempt.trial_boots.end()) {
    return false;
  }
  if (!attempt.first_synced_observation) {
    return true;
  }
  return !ack.clock_synced_at_ack &&
         std::any_of(ack_boot, attempt.trial_boots.end(), [&attempt](const ImageTrialBoot& boot) {
           return boot.os_boot_id == attempt.first_synced_observation->os_boot_id;
         });
}

bool valid_image_attempt(const ImageAttempt& attempt, std::string_view channel,
                         std::uint64_t revision) {
  return attempt.channel == channel && is_identity_text(attempt.channel) &&
         is_identity_text(attempt.artifact_id) && is_kernel_boot_id(attempt.source_os_boot_id) &&
         attempt.switching_revision != 0 && attempt.switching_revision <= revision &&
         is_optional_identity_text(attempt.original_slot) &&
         is_optional_identity_text(attempt.target_slot) &&
         (!attempt.original_slot || attempt.original_slot != attempt.target_slot) &&
         valid_trial_boots(attempt, revision) && valid_switching_send(attempt, revision) &&
         valid_trial_timing(attempt);
}

bool is_intent_result(ResultCode code) {
  return code == ResultCode::rolled_back || code == ResultCode::rolled_back_health ||
         code == ResultCode::rolled_back_dependency || code == ResultCode::rolled_back_manual ||
         code == ResultCode::rolled_back_load;
}

bool is_optional_release_name(const std::optional<std::string>& name) {
  return !name || is_valid_release_name(*name);
}

bool valid_directory_members(const ChannelRecord& channel) {
  const auto& rollback = channel.pending_rollback;
  return is_optional_release_name(channel.current_name) &&
         is_optional_release_name(channel.safe_name) &&
         is_optional_release_name(channel.target_name) &&
         (!rollback || (channel.kind != ChannelKind::image &&
                        is_valid_release_name(rollback->name) && is_intent_result(rollback->code)));
}

bool valid_rollback_intent(const ImageRollbackIntent& intent, std::string_view channel) {
  return intent.channel == channel && is_identity_text(intent.channel) &&
         is_identity_text(intent.artifact_id) && is_identity_text(intent.booted_slot) &&
         is_identity_text(intent.safe_slot) && intent.booted_slot != intent.safe_slot &&
         is_optional_identity_text(intent.safe_artifact_id) &&
         is_kernel_boot_id(intent.initiating_os_boot_id) && is_intent_result(intent.code) &&
         (intent.code == ResultCode::rolled_back ? intent.detail == "frozen" : !intent.detail);
}

}  // namespace

std::string_view to_string(ChannelState state) {
  for (auto [value, name] : kStates) {
    if (value == state) {
      return name;
    }
  }
  return {};
}

std::optional<ChannelState> parse_channel_state(std::string_view text) {
  for (auto [value, name] : kStates) {
    if (name == text) {
      return value;
    }
  }
  return std::nullopt;
}

std::string encode_state_document(const StateDocument& document) {
  OrderedJson object{{"format_version", document.format_version}};
  auto fields = write_fields(object);
  document_fields(document, fields);
  append_unknown(object, document.unknown);
  return object.dump(2, ' ', false, OrderedJson::error_handler_t::replace) + '\n';
}

Expected<StateDocument> decode_state_document(std::string_view json) {
  const auto object = parse_json(json);
  if (!object.is_object()) {
    return make_error(Errc::parse_failed, "state document must be a JSON object");
  }
  const auto format = read_format_version(object);
  if (!format) {
    return make_error(Errc::unsupported_format, "invalid state document format_version");
  }
  StateDocument document;
  document.format_version = *format;
  ObjectReader reader(object);
  reader.ignore("format_version");
  document_fields(document, reader);
  if (!reader.valid()) {
    return make_error(Errc::parse_failed,
                      "invalid state member: " + std::string(reader.invalid_field()));
  }
  if (document.next_result_id == 0) {
    return make_error(Errc::parse_failed, "invalid state member: next_result_id");
  }
  for (const auto& [name, channel] : document.channels) {
    if (!valid_directory_members(channel)) {
      return make_error(Errc::parse_failed, "invalid state member: directory package of " + name);
    }
    if (channel.image_attempt &&
        (channel.kind != ChannelKind::image ||
         !valid_image_attempt(*channel.image_attempt, name, document.revision))) {
      return make_error(Errc::parse_failed, "invalid state member: image_attempt");
    }
    if (channel.image_rollback_intent &&
        (channel.kind != ChannelKind::image ||
         !valid_rollback_intent(*channel.image_rollback_intent, name))) {
      return make_error(Errc::parse_failed, "invalid state member: image_rollback_intent");
    }
  }
  document.unknown = reader.unknown();
  return document;
}

Expected<ShippedVersions> decode_shipped_versions(std::string_view json) {
  const auto object = parse_json(json);
  if (!object.is_object()) {
    return make_error(Errc::parse_failed, "shipped versions must be a JSON object");
  }
  const auto format = read_format_version(object);
  if (!format) {
    return make_error(Errc::unsupported_format, "invalid shipped versions format_version");
  }
  ShippedVersions versions;
  versions.format_version = *format;
  ObjectReader reader(object);
  reader("channels", versions.channels, true);
  if (!reader.valid()) {
    return make_error(Errc::parse_failed, "invalid shipped versions channels");
  }
  return versions;
}

}  // namespace phm::runtime::state
