// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <phm/runtime/update/source_json.hpp>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace phm::runtime::update {
namespace {

using Json = nlohmann::json;
using OrderedJson = nlohmann::ordered_json;

const std::string* string_member(const Json& object, std::string_view name) {
  const auto member = object.find(name);
  return member == object.end() ? nullptr : member->get_ptr<const std::string*>();
}

std::optional<Version> parse_version(const Json& value) {
  const auto* text = value.get_ptr<const std::string*>();
  return text == nullptr ? std::nullopt : Version::parse(*text);
}

std::optional<Version> version_member(const Json& object) {
  const auto member = object.find("version");
  return member == object.end() ? std::nullopt : parse_version(*member);
}

bool read_optional_string(const Json& object, std::string_view name,
                          std::optional<std::string>& value) {
  const auto member = object.find(name);
  if (member == object.end()) {
    return true;
  }
  const auto* text = member->get_ptr<const std::string*>();
  if (text == nullptr) {
    return false;
  }
  value = *text;
  return true;
}

std::optional<ChannelTarget> parse_target(const Json& object) {
  const auto* channel = string_member(object, "channel");
  const auto* artifact_id = string_member(object, "artifact_id");
  const auto* name = string_member(object, "name");
  const auto version = version_member(object);
  if (channel == nullptr || artifact_id == nullptr || name == nullptr || !version) {
    return std::nullopt;
  }
  ChannelTarget result{.channel = *channel,
                       .artifact_id = *artifact_id,
                       .name = *name,
                       .version = *version,
                       .manifest_url = std::nullopt,
                       .signature_url = std::nullopt,
                       .bundle_url = std::nullopt};
  if (!read_optional_string(object, "manifest_url", result.manifest_url) ||
      !read_optional_string(object, "signature_url", result.signature_url) ||
      !read_optional_string(object, "bundle_url", result.bundle_url)) {
    return std::nullopt;
  }
  return result;
}

std::optional<FrozenVersion> parse_frozen(const Json& object) {
  const auto* channel = string_member(object, "channel");
  const auto* artifact_id = string_member(object, "artifact_id");
  const auto version = version_member(object);
  if (channel == nullptr || artifact_id == nullptr || !version) {
    return std::nullopt;
  }
  return FrozenVersion{.channel = *channel, .artifact_id = *artifact_id, .version = *version};
}

std::optional<FrozenVersion> parse_timeout_mark(const Json& object) {
  auto mark = parse_frozen(object);
  if (!mark || mark->channel.empty() || mark->artifact_id.empty()) {
    return std::nullopt;
  }
  return mark;
}

template <typename T, typename Parse>
bool read_optional_array(const Json& object, std::string_view name, std::vector<T>& values,
                         Parse parse) {
  const auto member = object.find(name);
  if (member == object.end()) {
    return true;
  }
  if (!member->is_array()) {
    return false;
  }
  for (const auto& item : *member) {
    auto parsed = parse(item);
    if (!parsed) {
      return false;
    }
    values.push_back(*std::move(parsed));
  }
  return true;
}

bool read_acknowledgement(const Json& object, std::optional<std::uint64_t>& value) {
  const auto member = object.find("acknowledged_result_id");
  if (member == object.end() || member->is_null()) {
    return true;
  }
  if (member->is_number_unsigned()) {
    value = member->get<std::uint64_t>();
    return true;
  }
  // A signed integer can represent zero if the JSON spelling is -0.
  if (member->is_number_integer() && member->get<std::int64_t>() == 0) {
    value = 0;
    return true;
  }
  return false;
}

Expected<std::vector<ChannelTarget>> read_targets(const Json& object) {
  const auto member = object.find("targets");
  if (member == object.end() || !member->is_array()) {
    return make_error(Errc::parse_failed, "source answer requires a targets array");
  }
  std::set<std::string> channels;
  std::vector<ChannelTarget> targets;
  for (const auto& item : *member) {
    auto target = parse_target(item);
    if (!target) {
      return make_error(Errc::parse_failed, "invalid target in source answer");
    }
    if (!channels.insert(target->channel).second) {
      return make_error(Errc::parse_failed, "duplicate target channel in source answer");
    }
    targets.push_back(*std::move(target));
  }
  return targets;
}

}  // namespace

std::string encode_target_query(const TargetQuery& query) {
  auto records = OrderedJson::array();
  for (const auto& record : query.unacknowledged_results) {
    records.push_back(
        OrderedJson{{"id", record.id},
                    {"channel", record.channel},
                    {"artifact_id", record.artifact_id},
                    {"version", record.version.to_string()},
                    {"code", to_string(record.code)},
                    {"detail", record.detail ? OrderedJson(*record.detail) : OrderedJson(nullptr)},
                    {"at", format_wall_time(record.at)}});
  }
  const OrderedJson object{{"unacknowledged_results", std::move(records)}};
  // Application-supplied strings must produce UTF-8 JSON even if they hold invalid bytes.
  return object.dump(-1, ' ', false, OrderedJson::error_handler_t::replace) + '\n';
}

Expected<TargetAnswer> decode_target_answer(std::string_view json) {
  // The JSON parser treats a raw zero byte as end of input. It is invalid JSON.
  if (json.find('\0') != std::string_view::npos) {
    return make_error(Errc::parse_failed, "invalid JSON in source answer");
  }
  const auto object = Json::parse(json, nullptr, false);
  if (!object.is_object()) {
    return make_error(Errc::parse_failed, "source answer must be a JSON object");
  }
  if (object.size() == 1) {
    const auto* error = string_member(object, "error");
    if (error != nullptr && *error == "edge_not_active") {
      return make_error(Errc::edge_not_active, "update source denied the device identity");
    }
  }
  auto targets = read_targets(object);
  if (!targets) {
    return Unexpected<Error>{targets.error()};
  }
  TargetAnswer result{.targets = std::move(targets).value(),
                      .frozen = {},
                      .timed_out_images = {},
                      .acknowledged_result_id = std::nullopt};
  if (!read_optional_array(object, "frozen", result.frozen, parse_frozen)) {
    return make_error(Errc::parse_failed, "invalid frozen array in source answer");
  }
  if (!read_optional_array(object, "timed_out_images", result.timed_out_images,
                           parse_timeout_mark)) {
    return make_error(Errc::parse_failed, "invalid timed_out_images array in source answer");
  }
  if (!read_acknowledgement(object, result.acknowledged_result_id)) {
    return make_error(Errc::parse_failed, "invalid acknowledged_result_id in source answer");
  }
  return result;
}

}  // namespace phm::runtime::update
