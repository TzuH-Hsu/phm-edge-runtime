// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "phm/runtime/error.hpp"

namespace phm::runtime::update {

// The systemd notification protocol, seen from the supervisor.
// Keep the stateless interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class ServiceNotifier {
 public:
  virtual ~ServiceNotifier() = default;
  // One datagram such as "READY=1", "WATCHDOG=1", "STOPPING=1", "STATUS=<text>".
  [[nodiscard]] virtual Expected<Done> notify(std::string_view message) = 0;
  // The service watchdog period, empty when systemd set none.
  [[nodiscard]] virtual std::optional<std::chrono::microseconds> watchdog_period() const = 0;
};

// Used when the supervisor does not run under systemd (no notification socket).
class NullNotifier final : public ServiceNotifier {
 public:
  [[nodiscard]] Expected<Done> notify(std::string_view message) override;  // always Done
  [[nodiscard]] std::optional<std::chrono::microseconds> watchdog_period() const override;
};

// AF_UNIX datagram socket; no libsystemd.
class NotifySocket final : public ServiceNotifier {
 public:
  // address: a filesystem path, or "@name" for the abstract namespace.
  [[nodiscard]] static Expected<std::unique_ptr<NotifySocket>> open(
      std::string address, std::optional<std::chrono::microseconds> watchdog_period);

  NotifySocket(const NotifySocket&) = delete;
  NotifySocket& operator=(const NotifySocket&) = delete;
  NotifySocket(NotifySocket&&) = delete;
  NotifySocket& operator=(NotifySocket&&) = delete;
  ~NotifySocket() override;  // closes the socket

  [[nodiscard]] Expected<Done> notify(std::string_view message) override;
  [[nodiscard]] std::optional<std::chrono::microseconds> watchdog_period() const override;

 private:
  NotifySocket(int fd, std::string address, std::optional<std::chrono::microseconds> period);
  int fd_;
  std::string address_;
  std::optional<std::chrono::microseconds> period_;
};

}  // namespace phm::runtime::update
