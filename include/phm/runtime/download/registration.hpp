// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/error.hpp"

namespace phm::runtime::state {
class StateStore;
}

namespace phm::runtime::download {

enum class RegistrationState : std::uint8_t { pending, active, retired };

// The cache fields stay public for registration-source implementations.
// NOLINTBEGIN(misc-non-private-member-variables-in-classes)
struct RegistrationStatus {
  RegistrationState status = RegistrationState::pending;
  std::optional<std::string> stop_reason;      // null or absent in the file: empty
  std::optional<WallTime> last_registered_at;  // null or absent in the file: empty
  // Set to a SHA-256 of the exact cache bytes when a legacy member is missing.
  std::optional<std::string> legacy_cache_sha256 = std::nullopt;
  [[nodiscard]] bool in_service() const noexcept {
    return status == RegistrationState::active && !stop_reason;
  }
};

// NOLINTEND(misc-non-private-member-variables-in-classes)

// How the application tells the library whether the device is in normal service.
// Preserve the stateless interface copy operations for derived classes.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class RegistrationSource {
 public:
  virtual ~RegistrationSource() = default;
  // An error means "not in service": the caller logs it and sends nothing.
  [[nodiscard]] virtual Expected<RegistrationStatus> read() = 0;
};

// Reads update.registration_file again on every call (no caching).
class RegistrationCacheFile final : public RegistrationSource {
 public:
  explicit RegistrationCacheFile(std::filesystem::path file);
  // not_found: no file. io_failed: cannot be read. parse_failed: not a JSON object;
  // status missing or not "pending"/"active"/"retired"; stop_reason present and neither
  // null nor a string; last_registered_at present and neither null nor an RFC 3339 UTC time.
  [[nodiscard]] Expected<RegistrationStatus> read() override;

 private:
  std::filesystem::path file_;
};

// One gate shared by queries, rechecks, download progress and new switches.
// A typed identity denial stays latched across restarts until the cache shows
// a new registration. Like StateStore, the gate is used on the update thread.
class RegistrationGate {
 public:
  RegistrationGate(RegistrationSource& source, state::StateStore& store);
  // False means ineligible. An error also blocks all update activity.
  [[nodiscard]] Expected<bool> check();
  // Persist the denial with the latest readable cache as its baseline.
  [[nodiscard]] Expected<Done> deny();

 private:
  [[nodiscard]] Expected<Done> persist_denial();
  [[nodiscard]] Expected<bool> check_latch(const RegistrationStatus& status);
  [[nodiscard]] Expected<bool> update_baseline(std::string_view expected,
                                               const RegistrationStatus& status);

  std::reference_wrapper<RegistrationSource> source_;
  std::reference_wrapper<state::StateStore> store_;
  std::optional<RegistrationStatus> last_valid_;
  std::optional<std::string> pending_denial_;
};

}  // namespace phm::runtime::download
