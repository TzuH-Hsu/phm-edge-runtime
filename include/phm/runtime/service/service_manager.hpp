// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

#include "phm/runtime/error.hpp"

namespace phm::runtime::service {

// systemd's ActiveState property.
enum class ActiveState : std::uint8_t {
  active,
  reloading,
  inactive,
  failed,
  activating,
  deactivating,
  maintenance,
  refreshing,
};

struct ServiceStatus {
  ActiveState active_state = ActiveState::inactive;
  std::uint32_t n_restarts = 0;  // systemd's NRestarts property

  friend bool operator==(const ServiceStatus&, const ServiceStatus&) = default;
};

// Controls the application's service. Tests replace it.
// Preserve the interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class ServiceManager {
 public:
  virtual ~ServiceManager() = default;
  // start, stop and restart return when the service manager has finished the
  // job. The application can still fail right after it; status() tells.
  [[nodiscard]] virtual Expected<Done> start(std::string_view unit) = 0;
  [[nodiscard]] virtual Expected<Done> stop(std::string_view unit) = 0;
  [[nodiscard]] virtual Expected<Done> restart(std::string_view unit) = 0;
  // Sends the named signal (e.g. "SIGHUP") to the unit's main process only.
  [[nodiscard]] virtual Expected<Done> send_signal(std::string_view unit,
                                                   std::string_view signal) = 0;
  [[nodiscard]] virtual Expected<ServiceStatus> status(std::string_view unit) = 0;
};

// Runs systemctl directly, without a shell. The unit's own TimeoutStartSec= and
// TimeoutStopSec= bound a call. Stateless; safe to call from several threads.
//
// invalid_argument: refused unit or signal name, nothing was run.
// external_command_failed: systemctl did not start or did not exit with 0.
// parse_failed: status() did not get the two properties.
class SystemctlServiceManager final : public ServiceManager {
 public:
  // A path, or a bare name that is looked up in PATH.
  explicit SystemctlServiceManager(std::filesystem::path systemctl_program = "systemctl");

  [[nodiscard]] Expected<Done> start(std::string_view unit) override;
  [[nodiscard]] Expected<Done> stop(std::string_view unit) override;
  [[nodiscard]] Expected<Done> restart(std::string_view unit) override;
  [[nodiscard]] Expected<Done> send_signal(std::string_view unit, std::string_view signal) override;
  [[nodiscard]] Expected<ServiceStatus> status(std::string_view unit) override;

 private:
  std::filesystem::path program_;
};

}  // namespace phm::runtime::service
