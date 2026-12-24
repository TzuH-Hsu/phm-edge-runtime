// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <system_error>
#include <utility>

#include "phm/runtime/channel/rauc_client.hpp"
#include "posix/run_command.hpp"

namespace phm::runtime::channel {
namespace {

using Json = nlohmann::json;

Unexpected<Error> unexpected_output(std::string_view command, std::string_view member) {
  return make_error(Errc::parse_failed,
                    "rauc " + std::string{command} + ": no valid " + std::string{member});
}

const Json* member(const Json* object, const char* key) {
  if (object == nullptr || !object->is_object()) {
    return nullptr;
  }
  const auto found = object->find(key);
  return found == object->end() ? nullptr : &*found;
}

std::optional<std::string> text(const Json* value) {
  const auto* found = value == nullptr ? nullptr : value->get_ptr<const std::string*>();
  return found == nullptr || found->empty() ? std::nullopt : std::optional{*found};
}

bool is_absent(const Json* value) { return value == nullptr || value->is_null(); }

std::optional<SlotState> parse_state(const std::optional<std::string>& name) {
  constexpr std::array<std::pair<std::string_view, SlotState>, 3> kStates{
      {{"booted", SlotState::booted},
       {"active", SlotState::active},
       {"inactive", SlotState::inactive}}};
  const auto* const found = std::ranges::find_if(
      kStates, [&](const auto& entry) { return name && entry.first == *name; });
  return found == kStates.end() ? std::nullopt : std::optional{found->second};
}

SlotBootStatus parse_boot_status(const std::string& name) {
  if (name == "good") {
    return SlotBootStatus::good;
  }
  return name == "bad" ? SlotBootStatus::bad : SlotBootStatus::unknown;
}

// One element of "slots": an object with the slot name as its only member.
std::optional<RaucSlot> parse_slot(const Json& entry) {
  if (!entry.is_object() || entry.size() != 1) {
    return std::nullopt;
  }
  const auto slot = entry.begin();
  const auto& values = slot.value();
  const auto slot_class = text(member(&values, "class"));
  const auto state = parse_state(text(member(&values, "state")));
  if (!slot_class || !state) {
    return std::nullopt;
  }
  const auto boot_status = text(member(&values, "boot_status"));
  return RaucSlot{
      .name = slot.key(),
      .slot_class = *slot_class,
      .bootname = text(member(&values, "bootname")),
      .state = *state,
      .boot_status = boot_status ? std::optional{parse_boot_status(*boot_status)} : std::nullopt};
}

// RAUC has one exit status for a refused bundle and for a fault of the device,
// so only its message tells them apart. Anything unknown is a fault: a refused
// bundle is blocked for good, a fault is tried again.
bool is_refusal(const posix::CommandResult& result) {
  constexpr std::array<std::string_view, 3> kRefusals{
      "signature verification failed: ", "Invalid bundle format: Signature ",
      "Failed to load manifest: "};
  // A wrong clock or a missing revocation list also fails the verification.
  constexpr std::array<std::string_view, 4> kDeviceFaults{"not yet valid", "has expired", "CRL",
                                                          "Failed to"};
  if (result.exit_status != 1) {
    return false;
  }
  std::istringstream lines{result.output.standard_error};
  for (std::string line; std::getline(lines, line);) {
    for (const auto refusal : kRefusals) {
      if (line.starts_with(refusal)) {
        const auto reason = std::string_view{line}.substr(refusal.size());
        return std::ranges::none_of(kDeviceFaults, [&](auto fault) {
          return reason.find(fault) != std::string_view::npos;
        });
      }
    }
  }
  return false;
}

// <class>.<index>, so neither an option nor "booted" or "other".
bool is_slot_name(std::string_view name) {
  const auto dot = name.find('.');
  const auto is_word = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-';
  };
  if (dot == std::string_view::npos || dot == 0 || name.front() == '-') {
    return false;
  }
  const auto index = name.substr(dot + 1);
  return !index.empty() && std::ranges::all_of(name.substr(0, dot), is_word) &&
         std::ranges::all_of(index, [](char c) { return c >= '0' && c <= '9'; });
}

Expected<Done> run(const std::filesystem::path& program, std::vector<std::string> arguments) {
  arguments.insert(arguments.begin(), program.string());
  const auto result = posix::run_command(std::move(arguments));
  return result ? Expected<Done>{Done{}} : Unexpected{result.error()};
}

}  // namespace

RaucCommandClient::RaucCommandClient(std::filesystem::path rauc_program)
    : program_{std::move(rauc_program)} {}

Expected<std::optional<verify::BundleManifest>> RaucCommandClient::info(
    const std::filesystem::path& bundle) {
  std::error_code error;
  if (!std::filesystem::is_regular_file(bundle, error) || !std::ifstream{bundle}) {
    return make_error(Errc::io_failed, "cannot read the bundle " + bundle.string());
  }
  // "json" does not contain the meta sections.
  const auto result = posix::run_command_any_status(
      {program_.string(), "info", "--output-format=json-2", bundle.string()});
  if (!result) {
    return Unexpected{result.error()};
  }
  if (is_refusal(result.value())) {
    return std::optional<verify::BundleManifest>{};
  }
  if (const auto& [status, output] = result.value(); status != 0) {
    return make_error(Errc::external_command_failed, "rauc info: exit status " +
                                                         std::to_string(status) + ": " +
                                                         posix::first_error_line(output));
  }
  const auto json = Json::parse(result.value().output.standard_output, nullptr, false);
  const auto* const update = member(&json, "update");
  const auto compatible = text(member(update, "compatible"));
  if (!compatible) {
    return unexpected_output("info", "update.compatible");
  }
  const auto* const minimum = member(member(member(&json, "meta"), "update"), "min_upgrade_from");
  if (!is_absent(minimum) && !minimum->is_string()) {
    return unexpected_output("info", "meta.update.min_upgrade_from");
  }
  return std::optional{verify::BundleManifest{
      .compatible = *compatible,
      // Empty when the bundle has none. The manifest check then rejects it.
      .version = text(member(update, "version")).value_or(""),
      .min_upgrade_from =
          is_absent(minimum) ? std::nullopt : std::optional{minimum->get<std::string>()}}};
}

Expected<Done> RaucCommandClient::install(const std::filesystem::path& bundle) {
  return run(program_, {"install", bundle.string()});
}

Expected<RaucSlotStatus> RaucCommandClient::status() {
  const auto result = posix::run_command({program_.string(), "status", "--output-format=json"});
  if (!result) {
    return Unexpected{result.error()};
  }
  const auto json = Json::parse(result.value().standard_output, nullptr, false);
  const auto booted = text(member(&json, "booted"));
  const auto* const slots = member(&json, "slots");
  if (!booted) {
    return unexpected_output("status", "booted");
  }
  if (slots == nullptr || !slots->is_array()) {
    return unexpected_output("status", "slots");
  }
  RaucSlotStatus status{
      .booted = *booted, .boot_primary = text(member(&json, "boot_primary")), .slots = {}};
  for (const auto& entry : *slots) {
    auto slot = parse_slot(entry);
    if (!slot) {
      return unexpected_output("status", "slot");
    }
    status.slots.push_back(std::move(*slot));
  }
  return status;
}

Expected<Done> RaucCommandClient::mark_booted_good() {
  return run(program_, {"status", "mark-good", "booted"});
}

Expected<Done> RaucCommandClient::mark_active(std::string_view slot_name) {
  if (!is_slot_name(slot_name)) {
    return make_error(Errc::invalid_argument, "not a slot name: " + std::string{slot_name});
  }
  return run(program_, {"status", "mark-active", std::string{slot_name}});
}

SystemctlRebooter::SystemctlRebooter(std::filesystem::path systemctl_program)
    : program_{std::move(systemctl_program)} {}

Expected<Done> SystemctlRebooter::request_reboot() { return run(program_, {"reboot"}); }

}  // namespace phm::runtime::channel
