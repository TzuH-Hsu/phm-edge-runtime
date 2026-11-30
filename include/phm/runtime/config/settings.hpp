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

// Plain data loaded from the update domain and provisioning.server_url.
// Tests may also construct it directly.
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
  // Defaults allow existing callers to keep using partial aggregate initialization.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::string server_url{};          // provisioning.server_url, an HTTPS origin
  std::string download_base_path{};  // update.download_base_path, a URL directory path
  // NOLINTEND(readability-redundant-member-init)

  friend bool operator==(const UpdateSettings&, const UpdateSettings&) = default;
};

// Reads the update settings and provisioning.server_url from the device
// configuration file (JSON with comments). Every setting is required.
[[nodiscard]] Expected<UpdateSettings> load_update_settings(
    const std::filesystem::path& config_file);

}  // namespace phm::runtime::config
