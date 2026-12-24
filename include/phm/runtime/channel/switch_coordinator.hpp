// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/channel/combination_check.hpp"
#include "phm/runtime/channel/directory_channel.hpp"
#include "phm/runtime/clock.hpp"
#include "phm/runtime/compat/compatibility.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/package_ref.hpp"
#include "phm/runtime/result_code.hpp"
#include "phm/runtime/service/service_manager.hpp"
#include "phm/runtime/state/state_store.hpp"

namespace phm::runtime::channel {

struct CoordinatorSettings {
  std::string application_unit;            // update.application_unit
  std::string model_reload_signal;         // update.model_reload_signal
  std::vector<std::string> channel_order;  // update.channel_order; other names are ignored
};

// Verifies an installed package before `current` points at it again: its
// signature under the current trust data, its manifest and its files.
using InstalledPackageCheck =
    std::function<Expected<Done>(const DirectoryChannel& channel, const PackageRef& package)>;

// What the coordinator works with. Everything must outlive it.
struct CoordinatorDependencies {
  std::vector<std::reference_wrapper<DirectoryChannel>> channels;
  std::reference_wrapper<state::StateStore> store;
  std::reference_wrapper<const Clock> clock;
  std::reference_wrapper<CombinationCheck> combination_check;
  std::reference_wrapper<service::ServiceManager> services;
  InstalledPackageCheck verify_installed;
};

struct ChannelMove {
  std::string channel;
  PackageRef from;
  PackageRef to;
  ResultCode code;  // the result recorded for `from`

  friend bool operator==(const ChannelMove&, const ChannelMove&) = default;
};

struct CoordinatorReport {
  // NOLINTBEGIN(readability-redundant-member-init)
  std::vector<ChannelMove> moves{};            // in the order they were made
  std::vector<compat::FailedField> failures{};  // of the combination found; for the log
  std::vector<std::string> refused{};  // channels whose package keeps the application stopped
  bool application_running = false;    // started, restarted, signalled or already running
  std::optional<Error> cleanup_error{};  // a rolled-back package could not be deleted
  // NOLINTEND(readability-redundant-member-init)
};

// Completes switches and rolls back the application and model channels, so that
// the application only runs with packages that work together.
//
// Every operation is recorded in the state file before `current` changes and
// completed there afterwards. After an error or a restart, repeat the call, or
// call ensure_compatible(): neither records a result twice. The image is not
// moved here. Not thread-safe: the thread that owns the channels calls it.
class SwitchCoordinator {
 public:
  SwitchCoordinator(CoordinatorSettings settings, CoordinatorDependencies dependencies);

  // Switches to a staged package, enters the trial, then does what
  // ensure_compatible() does. The channel's record must be `switching` with this
  // target. Its failure_count stays as it is. A model package is announced with
  // the reload signal, an application package with a restart.
  [[nodiscard]] Expected<CoordinatorReport> complete_switch(std::string_view channel,
                                                            const PackageRef& staged);

  // Returns the channel to its safe package, records `reason` for the package
  // it leaves, blocks that package and deletes it, then does what
  // ensure_compatible() does. Without an artifact ID there is nothing to block,
  // and the package stays until the next confirmation.
  // invalid_argument: `reason` is not rolled_back_health, rolled_back_boot,
  // rolled_back_manual or rolled_back_load. not_found: no other safe package.
  [[nodiscard]] Expected<CoordinatorReport> roll_back(std::string_view channel, ResultCode reason);

  // Finishes a recorded rollback and checks the current packages. If they do not
  // work together, moves channels to the last combination that was safe, else one
  // channel to its highest version that works, with rolled_back_dependency. If
  // nothing works, moves nothing, stops the application and records
  // rejected_incompatible once for each channel in `refused`. Otherwise it
  // starts the application, or restarts it when a package changed.
  [[nodiscard]] Expected<CoordinatorReport> ensure_compatible();

  // Call after `confirmed`, the current package, was recorded as safe. Records
  // the combination when every channel is safe, and deletes all packages of the
  // channel except `confirmed` and the one before it. Returns the deleted ones.
  [[nodiscard]] Expected<std::vector<PackageRef>> on_confirmed(std::string_view channel,
                                                               const PackageRef& confirmed);

 private:
  [[nodiscard]] DirectoryChannel* find(std::string_view name) const;
  [[nodiscard]] Expected<PackageCombination> running_packages() const;
  [[nodiscard]] bool usable(const DirectoryChannel& channel, const PackageRef& package) const;
  [[nodiscard]] Expected<std::optional<PackageRef>> preferred(
      const DirectoryChannel& channel) const;
  // Empty when no installed combination works. `fixed` names the channel that stays.
  [[nodiscard]] Expected<std::optional<PackageCombination>> find_combination(
      const PackageCombination& running, std::string_view fixed) const;

  [[nodiscard]] Expected<Done> record_rollbacks(const PackageCombination& running,
                                                const PackageCombination& wanted, ResultCode code);
  [[nodiscard]] Expected<Done> finish_rollbacks(CoordinatorReport& report);
  [[nodiscard]] Expected<Done> finish_rollback(DirectoryChannel& channel,
                                               const state::ChannelRecord& record,
                                               CoordinatorReport& report);

  [[nodiscard]] Expected<CoordinatorReport> settle(CoordinatorReport report, std::string_view fixed,
                                                   bool signal_is_enough);
  [[nodiscard]] Expected<CoordinatorReport> refuse(CoordinatorReport report);
  [[nodiscard]] Expected<CoordinatorReport> release(CoordinatorReport report,
                                                    const PackageCombination& running,
                                                    bool signal_is_enough);
  [[nodiscard]] Expected<Done> run_application(bool signal_is_enough);

  CoordinatorSettings settings_;
  CoordinatorDependencies dependencies_;
};

}  // namespace phm::runtime::channel
