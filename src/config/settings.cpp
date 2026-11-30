// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/config/settings.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include "phm/runtime/service/validation.hpp"

namespace phm::runtime::config {
namespace {

using Json = nlohmann::json;

std::optional<std::string> nonempty_string(const Json& value) {
  const auto* text = value.get_ptr<const Json::string_t*>();
  if (text == nullptr || text->empty()) {
    return std::nullopt;
  }
  return *text;
}

std::optional<std::filesystem::path> absolute_path(const Json& value) {
  const auto* text = value.get_ptr<const Json::string_t*>();
  if (text == nullptr || text->find('\0') != std::string::npos) {
    return std::nullopt;
  }
  std::filesystem::path path{*text};
  if (!path.is_absolute()) {
    return std::nullopt;
  }
  return path;
}

std::optional<std::int32_t> positive_number(const Json& value) {
  constexpr auto kMax = std::numeric_limits<std::int32_t>::max();
  if (const auto* number = value.get_ptr<const Json::number_unsigned_t*>()) {
    if (*number > 0 && *number <= kMax) {
      return static_cast<std::int32_t>(*number);
    }
  } else if (const auto* signed_number = value.get_ptr<const Json::number_integer_t*>()) {
    if (*signed_number > 0 && *signed_number <= kMax) {
      return static_cast<std::int32_t>(*signed_number);
    }
  }
  return std::nullopt;
}

bool is_valid_channel_name(std::string_view name) {
  constexpr auto kAllowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
  return !name.empty() && name.size() <= 64 && name != "." && name != ".." &&
         name.find_first_not_of(kAllowed) == std::string_view::npos;
}

std::optional<ChannelSettings> parse_channel(const Json& value) {
  const auto name = value.find("name");
  const auto kind = value.find("kind");
  const auto root = value.find("root_dir");
  if (name == value.end() || !name->is_string() || kind == value.end() || !kind->is_string()) {
    return std::nullopt;
  }
  const auto& channel_name = name->get_ref<const Json::string_t&>();
  const auto channel_kind = parse_channel_kind(kind->get_ref<const Json::string_t&>());
  if (!is_valid_channel_name(channel_name) || !channel_kind) {
    return std::nullopt;
  }
  if (*channel_kind == ChannelKind::image) {
    if (root != value.end()) {
      return std::nullopt;
    }
    return ChannelSettings{.name = channel_name, .kind = *channel_kind, .root_dir = std::nullopt};
  }
  auto root_dir = root == value.end() ? std::nullopt : absolute_path(*root);
  if (!root_dir) {
    return std::nullopt;
  }
  return ChannelSettings{
      .name = channel_name, .kind = *channel_kind, .root_dir = std::move(root_dir)};
}

std::optional<std::vector<ChannelSettings>> parse_channels(const Json& value) {
  if (!value.is_array() || value.empty() || value.size() > 3) {
    return std::nullopt;
  }
  std::vector<ChannelSettings> channels;
  for (const auto& entry : value) {
    auto channel = parse_channel(entry);
    if (!channel ||
        std::ranges::find(channels, channel->name, &ChannelSettings::name) != channels.end() ||
        std::ranges::find(channels, channel->kind, &ChannelSettings::kind) != channels.end()) {
      return std::nullopt;
    }
    channels.push_back(std::move(*channel));
  }
  return channels;
}

std::optional<std::vector<std::string>> parse_source_command(const Json& value) {
  if (!value.is_array() || value.empty() || !absolute_path(value.front())) {
    return std::nullopt;
  }
  std::vector<std::string> command;
  command.reserve(value.size());
  for (const auto& entry : value) {
    auto argument = nonempty_string(entry);
    if (!argument || argument->find('\0') != std::string::npos) {
      return std::nullopt;
    }
    command.push_back(std::move(*argument));
  }
  return command;
}

bool load_channel_order(const Json& value, UpdateSettings& settings) {
  if (!value.is_array() || value.size() != settings.channels.size()) {
    return false;
  }
  std::vector<std::string> order;
  for (const auto& entry : value) {
    auto name = nonempty_string(entry);
    if (!name || std::ranges::find(order, *name) != order.end() ||
        std::ranges::find(settings.channels, *name, &ChannelSettings::name) ==
            settings.channels.end()) {
      return false;
    }
    order.push_back(std::move(*name));
  }
  settings.channel_order = std::move(order);
  return true;
}

bool is_ascii_alphanumeric(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

bool is_dns_label(std::string_view label) {
  return !label.empty() && label.size() <= 63 && is_ascii_alphanumeric(label.front()) &&
         is_ascii_alphanumeric(label.back()) &&
         std::ranges::all_of(label, [](char ch) { return is_ascii_alphanumeric(ch) || ch == '-'; });
}

bool is_dns_or_ipv4_host(std::string_view host) {
  if (host.find_first_not_of("0123456789.") == std::string_view::npos) {
    in_addr address{};
    return ::inet_pton(AF_INET, std::string{host}.c_str(), &address) == 1;
  }
  if (host.ends_with('.')) {
    host.remove_suffix(1);
  }
  if (host.empty() || host.size() > 253 || host.ends_with('.')) {
    return false;
  }
  for (auto dot = host.find('.'); dot != std::string_view::npos; dot = host.find('.')) {
    if (!is_dns_label(host.substr(0, dot))) {
      return false;
    }
    host.remove_prefix(dot + 1);
  }
  return is_dns_label(host);
}

bool is_valid_port_suffix(std::string_view suffix) {
  if (suffix.empty()) {
    return true;
  }
  if (!suffix.starts_with(':') || suffix.size() == 1) {
    return false;
  }
  suffix.remove_prefix(1);
  std::uint16_t port = 0;
  const auto* end =
      suffix.data() + suffix.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  // from_chars reads only the bounded range.
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
  const auto parsed = std::from_chars(suffix.data(), end, port);
  return parsed.ec == std::errc{} && parsed.ptr == end && port > 0;
}

bool is_valid_ipv6_authority(std::string_view authority) {
  const auto close = authority.find(']');
  if (close == std::string_view::npos || !is_valid_port_suffix(authority.substr(close + 1))) {
    return false;
  }
  const auto host = authority.substr(1, close - 1);
  in6_addr address{};
  return host.find('\0') == std::string_view::npos &&
         ::inet_pton(AF_INET6, std::string{host}.c_str(), &address) == 1;
}

bool is_https_origin(std::string_view url) {
  constexpr std::string_view kPrefix = "https://";
  const auto ascii_lower = [](char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
  };
  if (!std::ranges::equal(url.substr(0, kPrefix.size()), kPrefix, {}, ascii_lower)) {
    return false;
  }
  const auto authority = url.substr(kPrefix.size());
  if (authority.starts_with('[')) {
    return is_valid_ipv6_authority(authority);
  }
  const auto colon = authority.find(':');
  return is_dns_or_ipv4_host(authority.substr(0, colon)) &&
         (colon == std::string_view::npos || is_valid_port_suffix(authority.substr(colon)));
}

bool is_unambiguous_escape(std::string_view hex) {
  unsigned byte = 0;
  const auto* end =
      hex.data() + hex.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  // from_chars reads only the bounded range.
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
  const auto parsed = std::from_chars(hex.data(), end, byte, 16);
  return parsed.ec == std::errc{} && parsed.ptr == end && byte >= 0x20 && byte != 0x7f &&
         std::string_view{"/\\.%?#"}.find(static_cast<char>(byte)) == std::string_view::npos;
}

bool is_download_path_segment(std::string_view segment) {
  if (segment.empty() || segment == "." || segment == "..") {
    return false;
  }
  constexpr std::string_view kPunctuation = "-._~!$&'()*+,;=:@";
  while (!segment.empty()) {
    const auto ch = segment.front();
    if (ch == '%') {
      if (segment.size() < 3 || !is_unambiguous_escape(segment.substr(1, 2))) {
        return false;
      }
      segment.remove_prefix(3);
    } else if (is_ascii_alphanumeric(ch) || kPunctuation.find(ch) != std::string_view::npos) {
      segment.remove_prefix(1);
    } else {
      return false;
    }
  }
  return true;
}

bool is_download_base_path(std::string_view path) {
  if (path.size() < 3 || !path.starts_with('/') || !path.ends_with('/')) {
    return false;
  }
  path.remove_prefix(1);
  for (auto slash = path.find('/'); slash != std::string_view::npos; slash = path.find('/')) {
    if (!is_download_path_segment(path.substr(0, slash))) {
      return false;
    }
    path.remove_prefix(slash + 1);
  }
  return true;
}

template <bool (*Validate)(std::string_view)>
std::optional<std::string> validated_string(const Json& value) {
  auto text = nonempty_string(value);
  if (!text || !Validate(*text)) {
    return std::nullopt;
  }
  return text;
}

template <auto Member, auto Parse>
bool load_field(const Json& value, UpdateSettings& settings) {
  auto parsed = Parse(value);
  if (!parsed) {
    return false;
  }
  using Field = std::remove_cvref_t<decltype(settings.*Member)>;
  settings.*Member = static_cast<Field>(std::move(*parsed));
  return true;
}

struct Setting {
  std::string_view key;
  bool (*load)(const Json&, UpdateSettings&);
};

constexpr auto kSettings = std::to_array<Setting>({
    {.key = "channels", .load = load_field<&UpdateSettings::channels, parse_channels>},
    {.key = "source_command",
     .load = load_field<&UpdateSettings::source_command, parse_source_command>},
    {.key = "source_timeout_s",
     .load = load_field<&UpdateSettings::source_timeout_s, positive_number>},
    {.key = "channel_order", .load = load_channel_order},
    {.key = "state_file", .load = load_field<&UpdateSettings::state_file, absolute_path>},
    {.key = "shipped_versions_file",
     .load = load_field<&UpdateSettings::shipped_versions_file, absolute_path>},
    {.key = "staging_dir", .load = load_field<&UpdateSettings::staging_dir, absolute_path>},
    {.key = "poll_interval_s",
     .load = load_field<&UpdateSettings::poll_interval_s, positive_number>},
    {.key = "retry_initial_s",
     .load = load_field<&UpdateSettings::retry_initial_s, positive_number>},
    {.key = "retry_max_backoff_s",
     .load = load_field<&UpdateSettings::retry_max_backoff_s, positive_number>},
    {.key = "tls_client_cert_file",
     .load = load_field<&UpdateSettings::tls_client_cert_file, absolute_path>},
    {.key = "tls_client_key_file",
     .load = load_field<&UpdateSettings::tls_client_key_file, absolute_path>},
    {.key = "tls_ca_file", .load = load_field<&UpdateSettings::tls_ca_file, absolute_path>},
    {.key = "registration_file",
     .load = load_field<&UpdateSettings::registration_file, absolute_path>},
    {.key = "trust_root_dir", .load = load_field<&UpdateSettings::trust_root_dir, absolute_path>},
    {.key = "revocation_list_file",
     .load = load_field<&UpdateSettings::revocation_list_file, absolute_path>},
    {.key = "image_compatible",
     .load = load_field<&UpdateSettings::image_compatible, nonempty_string>},
    {.key = "image_version_file",
     .load = load_field<&UpdateSettings::image_version_file, absolute_path>},
    {.key = "trial_period_days",
     .load = load_field<&UpdateSettings::trial_period_days, positive_number>},
    {.key = "rollback_after_failures",
     .load = load_field<&UpdateSettings::rollback_after_failures, positive_number>},
    {.key = "os_confirm_timeout_s",
     .load = load_field<&UpdateSettings::os_confirm_timeout_s, positive_number>},
    {.key = "health_check_interval_s",
     .load = load_field<&UpdateSettings::health_check_interval_s, positive_number>},
    {.key = "heartbeat_interval_s",
     .load = load_field<&UpdateSettings::heartbeat_interval_s, positive_number>},
    {.key = "warmup_s", .load = load_field<&UpdateSettings::warmup_s, positive_number>},
    {.key = "health_zero_run",
     .load = load_field<&UpdateSettings::health_zero_run, positive_number>},
    {.key = "backlog_wait_max_s",
     .load = load_field<&UpdateSettings::backlog_wait_max_s, positive_number>},
    {.key = "probe_file", .load = load_field<&UpdateSettings::probe_file, absolute_path>},
    {.key = "application_unit",
     .load = load_field<&UpdateSettings::application_unit,
                        validated_string<service::is_valid_unit_name>>},
    {.key = "model_reload_signal",
     .load = load_field<&UpdateSettings::model_reload_signal,
                        validated_string<service::is_valid_signal_name>>},
    {.key = "rescue_log_file", .load = load_field<&UpdateSettings::rescue_log_file, absolute_path>},
    {.key = "download_base_path",
     .load =
         load_field<&UpdateSettings::download_base_path, validated_string<is_download_base_path>>},
});

Expected<std::string> read_config(const std::filesystem::path& path) {
  if (path.native().find('\0') != std::filesystem::path::string_type::npos) {
    return make_error(Errc::io_failed, "cannot open update configuration");
  }
  const auto close_file = [](std::FILE* file) {
    // Read errors have already been checked before closing this read-only stream.
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory)
    static_cast<void>(std::fclose(file));
  };
  const std::unique_ptr<std::FILE, decltype(close_file)> input{std::fopen(path.c_str(), "rb"),
                                                               close_file};
  if (!input) {
    return make_error(Errc::io_failed, "cannot open update configuration");
  }
  std::string text;
  std::array<char, 4096> chunk{};
  while (std::feof(input.get()) == 0) {
    const auto count = std::fread(chunk.data(), 1, chunk.size(), input.get());
    if (std::ferror(input.get()) != 0) {
      return make_error(Errc::io_failed, "cannot read update configuration");
    }
    text.append(chunk.data(), count);
  }
  return text;
}

}  // namespace

Expected<UpdateSettings> load_update_settings(const std::filesystem::path& config_file) {
  const auto text = read_config(config_file);
  if (!text) {
    return Unexpected<Error>{text.error()};
  }
  const auto config = Json::parse(text.value(), nullptr, false, true);
  if (config.is_discarded() || text.value().find('\0') != std::string::npos) {
    return make_error(Errc::parse_failed, "update configuration is not valid JSON");
  }
  if (!config.is_object()) {
    return make_error(Errc::config_invalid,
                      "invalid update.channels: expected a configuration object");
  }
  const auto update = config.find("update");
  if (update == config.end()) {
    return make_error(Errc::config_missing, "missing update.channels");
  }
  if (!update->is_object()) {
    return make_error(Errc::config_invalid, "invalid update.channels: expected an update object");
  }
  UpdateSettings settings;
  for (const auto& setting : kSettings) {
    const auto value = update->find(setting.key);
    if (value == update->end()) {
      return make_error(Errc::config_missing, "missing update." + std::string{setting.key});
    }
    if (!setting.load(*value, settings)) {
      return make_error(Errc::config_invalid, "invalid update." + std::string{setting.key});
    }
  }
  const auto provisioning = config.find("provisioning");
  if (provisioning == config.end()) {
    return make_error(Errc::config_missing, "missing provisioning.server_url");
  }
  if (!provisioning->is_object()) {
    return make_error(Errc::config_invalid, "invalid provisioning.server_url");
  }
  const auto origin = provisioning->find("server_url");
  if (origin == provisioning->end()) {
    return make_error(Errc::config_missing, "missing provisioning.server_url");
  }
  if (!load_field<&UpdateSettings::server_url, validated_string<is_https_origin>>(*origin,
                                                                                  settings)) {
    return make_error(Errc::config_invalid, "invalid provisioning.server_url");
  }
  return settings;
}

}  // namespace phm::runtime::config
