// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <concepts>
#include <cstdint>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <phm/runtime/state/state_document.hpp>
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

bool read_value(const Json& value, ChannelRecord& output) {
  ObjectReader reader(value);
  channel_fields(output, reader);
  image_fields(output, reader);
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
  ObjectReader reader(value);
  health_fields(output, reader);
  return reader.valid();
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

OrderedJson write_value(const ChannelRecord& value) {
  auto object = OrderedJson::object();
  auto fields = write_fields(object);
  channel_fields(value, fields);
  if (value.kind == ChannelKind::image) {
    image_fields(value, fields);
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
  auto object = OrderedJson::object();
  auto fields = write_fields(object);
  health_fields(value, fields);
  return object;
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
