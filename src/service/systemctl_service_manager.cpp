// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "phm/runtime/service/service_manager.hpp"
#include "phm/runtime/service/validation.hpp"
#include "posix/run_command.hpp"

namespace phm::runtime::service {
namespace {

Unexpected<Error> invalid_unit() {
  return make_error(Errc::invalid_argument, "invalid service unit name");
}

Expected<Done> run_verb(const std::filesystem::path& program, std::string_view verb,
                        std::string_view unit) {
  if (!is_valid_unit_name(unit)) {
    return invalid_unit();
  }
  const auto result = posix::run_command({program.string(), std::string{verb}, std::string{unit}});
  return result ? Expected<Done>{Done{}} : Unexpected{result.error()};
}

// The value of a "<name>=<value>" line; the last one wins.
std::optional<std::string_view> property(std::string_view output, std::string_view name) {
  std::optional<std::string_view> value;
  while (!output.empty()) {
    const auto line = output.substr(0, output.find('\n'));
    if (line.starts_with(name) && line.substr(name.size()).starts_with('=')) {
      value = line.substr(name.size() + 1);
    }
    output.remove_prefix(std::min(line.size() + 1, output.size()));
  }
  return value;
}

std::optional<ActiveState> parse_active_state(std::string_view text) {
  using enum ActiveState;
  constexpr std::array<std::pair<std::string_view, ActiveState>, 8> kStates{{
      {"active", active},
      {"reloading", reloading},
      {"inactive", inactive},
      {"failed", failed},
      {"activating", activating},
      {"deactivating", deactivating},
      {"maintenance", maintenance},
      {"refreshing", refreshing},
  }};
  const auto* const found =
      std::ranges::find(kStates, text, &std::pair<std::string_view, ActiveState>::first);
  return found == kStates.end() ? std::nullopt : std::optional{found->second};
}

std::optional<std::uint32_t> parse_count(std::string_view text) {
  std::uint32_t count = 0;
  // The end pointer bounds the input; from_chars does not require a terminator.
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,bugprone-suspicious-stringview-data-usage)
  const auto* const end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, count);
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,bugprone-suspicious-stringview-data-usage)
  return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional{count} : std::nullopt;
}

}  // namespace

SystemctlServiceManager::SystemctlServiceManager(std::filesystem::path systemctl_program)
    : program_{std::move(systemctl_program)} {}

Expected<Done> SystemctlServiceManager::start(std::string_view unit) {
  return run_verb(program_, "start", unit);
}

Expected<Done> SystemctlServiceManager::stop(std::string_view unit) {
  return run_verb(program_, "stop", unit);
}

Expected<Done> SystemctlServiceManager::restart(std::string_view unit) {
  return run_verb(program_, "restart", unit);
}

Expected<Done> SystemctlServiceManager::send_signal(std::string_view unit,
                                                    std::string_view signal) {
  if (!is_valid_unit_name(unit)) {
    return invalid_unit();
  }
  if (!is_valid_signal_name(signal)) {
    return make_error(Errc::invalid_argument, "signal name is not allowed");
  }
  const auto result = posix::run_command({program_.string(), "kill", "--kill-whom=main",
                                          "--signal=" + std::string{signal}, std::string{unit}});
  return result ? Expected<Done>{Done{}} : Unexpected{result.error()};
}

Expected<ServiceStatus> SystemctlServiceManager::status(std::string_view unit) {
  if (!is_valid_unit_name(unit)) {
    return invalid_unit();
  }
  const auto result = posix::run_command({program_.string(), "show", "--property=ActiveState",
                                          "--property=NRestarts", std::string{unit}});
  if (!result) {
    return Unexpected{result.error()};
  }
  const std::string_view output = result.value().standard_output;
  const auto state = parse_active_state(property(output, "ActiveState").value_or(""));
  const auto restarts = parse_count(property(output, "NRestarts").value_or(""));
  if (!state || !restarts) {
    return make_error(Errc::parse_failed, "systemctl show " + std::string{unit} +
                                              ": no valid ActiveState and NRestarts");
  }
  return ServiceStatus{.active_state = *state, .n_restarts = *restarts};
}

}  // namespace phm::runtime::service
