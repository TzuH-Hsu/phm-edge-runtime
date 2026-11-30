// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/error.hpp"

namespace phm::runtime::config {

struct ChannelSettings {
  std::string name;
  ChannelKind kind = ChannelKind::model;
  std::optional<std::filesystem::path> root_dir;  // set for application and model, empty for image

  friend bool operator==(const ChannelSettings&, const ChannelSettings&) = default;
};

// One member per key of the update domain; the member name is the key without
// "update.". Plain data: the loader fills it, tests may build it directly.
struct UpdateSettings {
  std::vector<ChannelSettings> channels;
  std::vector<std::string> source_command;
  std::chrono::seconds source_timeout_s{};
  std::vector<std::string> channel_order;
  std::filesystem::path state_file;
  std::filesystem::path shipped_versions_file;
  std::filesystem::path staging_dir;
  std::chrono::seconds poll_interval_s{};
  std::chrono::seconds retry_initial_s{};
  std::chrono::seconds retry_max_backoff_s{};
  std::filesystem::path tls_client_cert_file;
  std::filesystem::path tls_client_key_file;
  std::filesystem::path tls_ca_file;
  std::filesystem::path registration_file;
  std::filesystem::path trust_root_dir;
  std::filesystem::path revocation_list_file;
  std::string image_compatible;
  std::filesystem::path image_version_file;
  std::chrono::days trial_period_days{};
  std::uint32_t rollback_after_failures = 0;
  std::chrono::seconds os_confirm_timeout_s{};
  std::chrono::seconds health_check_interval_s{};
  std::chrono::seconds backlog_wait_max_s{};
  std::chrono::seconds heartbeat_interval_s{};
  std::chrono::seconds warmup_s{};
  std::uint32_t health_zero_run = 0;
  std::filesystem::path probe_file;
  std::string application_unit;
  std::string model_reload_signal;
  std::filesystem::path rescue_log_file;

  friend bool operator==(const UpdateSettings&, const UpdateSettings&) = default;
};

// Reads the "update" object of the device configuration file (JSON with
// comments). Every key is required; there are no built-in values.
[[nodiscard]] Expected<UpdateSettings> load_update_settings(
    const std::filesystem::path& config_file);

}  // namespace phm::runtime::config
