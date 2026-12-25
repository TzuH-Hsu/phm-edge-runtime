// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/error.hpp"
#include "phm/runtime/verify/manifest.hpp"

namespace phm::runtime::channel {

enum class SlotState : std::uint8_t { booted, active, inactive };
enum class SlotBootStatus : std::uint8_t { good, bad, unknown };

// Explicit defaults support partial aggregate initialization.
// NOLINTBEGIN(readability-redundant-member-init)
struct RaucSlot {
  std::string name;                       // "rootfs.0"
  std::string slot_class;                 // "rootfs"
  std::optional<std::string> bootname{};  // "A"; empty for a slot that does not boot
  SlotState state = SlotState::inactive;
  std::optional<SlotBootStatus> boot_status{};  // empty for a slot that does not boot

  friend bool operator==(const RaucSlot&, const RaucSlot&) = default;
};

struct RaucSlotStatus {
  std::string booted;  // bootname of the booted slot
  // Name of the slot that the bootloader tries first. Empty when RAUC cannot
  // tell: the caller must not take that for one slot or the other.
  std::optional<std::string> boot_primary{};
  std::vector<RaucSlot> slots;

  friend bool operator==(const RaucSlotStatus&, const RaucSlotStatus&) = default;
};
// NOLINTEND(readability-redundant-member-init)

// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class RaucClient {
 public:
  virtual ~RaucClient() = default;
  // Lets RAUC check the bundle and its signature. Empty: RAUC refused it.
  // A fault of the device is an error instead.
  [[nodiscard]] virtual Expected<std::optional<verify::BundleManifest>> info(
      const std::filesystem::path& bundle) = 0;
  // Writes the bundle to the inactive slot. Whether RAUC also activates that
  // slot depends on `activate-installed` in its system configuration.
  [[nodiscard]] virtual Expected<Done> install(const std::filesystem::path& bundle) = 0;
  [[nodiscard]] virtual Expected<RaucSlotStatus> status() = 0;
  [[nodiscard]] virtual Expected<Done> mark_booted_good() = 0;
  // Makes the slot with this name, such as "rootfs.1", the next one to boot.
  [[nodiscard]] virtual Expected<Done> mark_active(std::string_view slot_name) = 0;
};

// Runs the `rauc` command line without a shell. Needs RAUC 1.10 or later for
// the meta sections in `rauc info`. Stateless; several threads can use it.
//
// external_command_failed: rauc could not be started, or failed.
// parse_failed: its output lacks a member that is used here.
class RaucCommandClient final : public RaucClient {
 public:
  // A path, or a name that is looked up in PATH.
  explicit RaucCommandClient(std::filesystem::path rauc_program);

  // io_failed: the bundle is not a readable file. That says nothing about it.
  [[nodiscard]] Expected<std::optional<verify::BundleManifest>> info(
      const std::filesystem::path& bundle) override;
  [[nodiscard]] Expected<Done> install(const std::filesystem::path& bundle) override;
  [[nodiscard]] Expected<RaucSlotStatus> status() override;
  [[nodiscard]] Expected<Done> mark_booted_good() override;
  // invalid_argument: not a name of the form <class>.<index>.
  [[nodiscard]] Expected<Done> mark_active(std::string_view slot_name) override;

 private:
  std::filesystem::path program_;
};

// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class Rebooter {
 public:
  virtual ~Rebooter() = default;
  // Asks the system to reboot. Returns when the request is accepted.
  [[nodiscard]] virtual Expected<Done> request_reboot() = 0;
};

// Runs `systemctl reboot` without a shell.
class SystemctlRebooter final : public Rebooter {
 public:
  explicit SystemctlRebooter(std::filesystem::path systemctl_program);
  [[nodiscard]] Expected<Done> request_reboot() override;

 private:
  std::filesystem::path program_;
};

}  // namespace phm::runtime::channel
