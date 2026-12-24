// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <phm/runtime/verify/manifest.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "phm/runtime/package_ref.hpp"
#include "verify/manifest_json.hpp"

namespace phm::runtime::verify {
namespace {

using Json = nlohmann::json;
constexpr std::uint64_t supported_model_schema = 1;

struct InvalidMember {
  std::string name;
};

[[noreturn]] void invalid_member(std::string_view name) { throw InvalidMember{std::string{name}}; }

const Json& required(const Json& object, std::string_view key, std::string_view name) {
  const auto member = object.find(key);
  if (member == object.end()) {
    invalid_member(name);
  }
  return *member;
}

const Json& object_member(const Json& object, std::string_view key, std::string_view name) {
  const auto& value = required(object, key, name);
  if (!value.is_object()) {
    invalid_member(name);
  }
  return value;
}

const std::string& string_value(const Json& value, std::string_view name) {
  const auto* text = value.get_ptr<const std::string*>();
  if (text == nullptr) {
    invalid_member(name);
  }
  return *text;
}

Version version_value(const Json& value, std::string_view name) {
  const auto version = Version::parse(string_value(value, name));
  if (!version) {
    invalid_member(name);
  }
  return *version;
}

const std::string& release_name(const Json& object, std::string_view key, std::string_view name) {
  const auto& text = string_value(required(object, key, name), name);
  if (!is_valid_release_name(text)) {
    invalid_member(name);
  }
  return text;
}

std::optional<Version> upgrade_from(const Json& object) {
  constexpr std::string_view name = "min_upgrade_from";
  const auto member = object.find(name);
  if (member == object.end() || member->is_null()) {
    return std::nullopt;
  }
  return version_value(*member, name);
}

std::uint64_t unsigned_value(const Json& value, std::string_view name) {
  if (value.is_number_unsigned()) {
    return value.get<std::uint64_t>();
  }
  // JSON -0 has the integer value zero.
  if (value.is_number_integer() && value.get<std::int64_t>() == 0) {
    return 0;
  }
  invalid_member(name);
}

std::uint32_t contract_version(const Json& value, std::string_view name) {
  const auto number = unsigned_value(value, name);
  if (number == 0 || number > std::numeric_limits<std::uint32_t>::max()) {
    invalid_member(name);
  }
  return static_cast<std::uint32_t>(number);
}

const std::string& sha256_member(const Json& object, std::string_view name) {
  const auto& digest = string_value(required(object, "sha256", name), name);
  if (digest.size() != 64 || !std::ranges::all_of(digest, [](char digit) {
        return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
      })) {
    invalid_member(name);
  }
  return digest;
}

std::optional<RawField> raw_field(const Json& object, std::string_view name) {
  const auto member = object.find(name);
  if (member == object.end()) {
    return std::nullopt;
  }
  const auto* text = member->get_ptr<const std::string*>();
  if (text != nullptr) {
    return RawField{.is_string = true, .text = *text};
  }
  return RawField{.is_string = false, .text = member->dump()};
}

ManifestFile application_file(const Json& item, std::size_t index) {
  const auto name = "files[" + std::to_string(index) + "]";
  if (!item.is_object()) {
    invalid_member(name);
  }
  const auto path = name + ".path";
  const auto size = name + ".size";
  return ManifestFile{
      .path = string_value(required(item, "path", path), path),
      .sha256 = sha256_member(item, name + ".sha256"),
      .size = unsigned_value(required(item, "size", size), size),
      .mode = raw_field(item, "mode"),
  };
}

std::vector<ManifestFile> application_files(const Json& object) {
  const auto& array = required(object, "files", "files");
  if (!array.is_array()) {
    invalid_member("files");
  }

  std::vector<ManifestFile> files;
  files.reserve(array.size());
  for (const auto& item : array) {
    files.push_back(application_file(item, files.size()));
  }
  return files;
}

ContractRange application_contract(const Json& object) {
  const auto& value = object_member(object, "runtime_contract", "runtime_contract");
  constexpr std::string_view min_name = "runtime_contract.min";
  constexpr std::string_view max_name = "runtime_contract.max";
  const auto minimum = contract_version(required(value, "min", min_name), min_name);
  const auto maximum = contract_version(required(value, "max", max_name), max_name);
  if (minimum > maximum) {
    invalid_member("runtime_contract");
  }
  return ContractRange{.min = minimum, .max = maximum};
}

std::vector<std::uint32_t> application_feature_versions(const Json& object) {
  constexpr std::string_view name = "feature_set_version";
  const auto& array = required(object, name, name);
  if (!array.is_array() || array.empty()) {
    invalid_member(name);
  }
  std::vector<std::uint32_t> versions;
  versions.reserve(array.size());
  for (const auto& item : array) {
    const auto member_name = "feature_set_version[" + std::to_string(versions.size()) + "]";
    versions.push_back(contract_version(item, member_name));
  }
  return versions;
}

Manifest application_manifest(const Json& object, const std::string& channel) {
  return Manifest{
      .channel = channel,
      .name = release_name(object, "name", "name"),
      .version = version_value(required(object, "version", "version"), "version"),
      .files = application_files(object),
      .min_upgrade_from = upgrade_from(object),
      .fields =
          ApplicationFields{
              .runtime_contract = application_contract(object),
              .feature_set_version = application_feature_versions(object),
              .min_os_version = version_value(required(object, "min_os_version", "min_os_version"),
                                              "min_os_version"),
              .entrypoint = raw_field(object, "entrypoint"),
          },
  };
}

Expected<Manifest> model_manifest(const Json& object, const std::string& channel) {
  constexpr std::string_view schema_name = "schema_version";
  const auto schema = unsigned_value(required(object, schema_name, schema_name), schema_name);
  if (schema == 0) {
    invalid_member(schema_name);
  }
  if (schema != supported_model_schema) {
    return make_error(Errc::unsupported_format, "unsupported model schema_version");
  }
  const auto& model = object_member(object, "model", "model");
  const auto version = version_value(required(model, "version", "model.version"), "model.version");
  const auto minimum = upgrade_from(object);
  if (minimum && *minimum >= version) {
    invalid_member("min_upgrade_from");
  }
  const auto& input = object_member(object, "input", "input");
  const auto& feature_contract = object_member(input, "feature_contract", "input.feature_contract");
  constexpr std::string_view runtime_name = "runtime_contract";
  constexpr std::string_view feature_name = "input.feature_contract.feature_set_version";
  return Manifest{
      .channel = channel,
      .name = release_name(model, "model_id", "model.model_id"),
      .version = version,
      .files = {ManifestFile{
          .path = string_value(required(model, "path", "model.path"), "model.path"),
          .sha256 = sha256_member(model, "model.sha256"),
          .size = std::nullopt,
          .mode = std::nullopt,
      }},
      .min_upgrade_from = minimum,
      .fields =
          ModelFields{
              .runtime_contract =
                  contract_version(required(object, runtime_name, runtime_name), runtime_name),
              .feature_set_version = contract_version(
                  required(feature_contract, "feature_set_version", feature_name), feature_name),
          },
  };
}

}  // namespace

namespace detail {

Expected<Json> parse_manifest_json(std::string_view json) {
  // The JSON parser treats a raw zero byte as end of input.
  if (json.find('\0') != std::string_view::npos) {
    return make_error(Errc::parse_failed, "invalid JSON in manifest");
  }
  auto object = Json::parse(json, nullptr, false);
  if (!object.is_object()) {
    return make_error(Errc::parse_failed, "manifest must be a JSON object");
  }
  return object;
}

Expected<std::string> parse_layer(const Json& object) {
  const auto member = object.find("channel");
  if (member != object.end()) {
    const auto* layer = member->get_ptr<const std::string*>();
    if (layer != nullptr && !layer->empty()) {
      return *layer;
    }
  }
  return make_error(Errc::parse_failed, "invalid manifest member channel");
}

Expected<Manifest> parse_manifest_fields(const Json& object, const std::string& layer,
                                         ChannelKind kind) {
  try {
    if (kind == ChannelKind::model) {
      return model_manifest(object, layer);
    }
    return application_manifest(object, layer);
  } catch (const InvalidMember& invalid) {
    return make_error(Errc::parse_failed, "invalid manifest member " + invalid.name);
  }
}

}  // namespace detail

Expected<Manifest> parse_manifest(std::string_view json, ChannelKind kind) {
  if (kind != ChannelKind::application && kind != ChannelKind::model) {
    return make_error(Errc::invalid_argument, "channel kind has no directory manifest");
  }
  const auto object = detail::parse_manifest_json(json);
  if (!object) {
    return Unexpected<Error>{object.error()};
  }
  const auto layer = detail::parse_layer(object.value());
  if (!layer) {
    return Unexpected<Error>{layer.error()};
  }
  return detail::parse_manifest_fields(object.value(), layer.value(), kind);
}

std::optional<std::string> normalise_listed_path(std::string_view path) {
  if (path.starts_with('/') || path.find('\0') != std::string_view::npos) {
    return std::nullopt;
  }

  std::string normalised;
  while (!path.empty()) {
    const auto slash = path.find('/');
    const auto component = path.substr(0, slash);
    if (component == "..") {
      return std::nullopt;
    }
    if (!component.empty() && component != ".") {
      if (!normalised.empty()) {
        normalised += '/';
      }
      normalised += component;
    }
    if (slash == std::string_view::npos) {
      break;
    }
    path.remove_prefix(slash + 1);
  }
  if (normalised.empty()) {
    return std::nullopt;
  }
  return normalised;
}

}  // namespace phm::runtime::verify
