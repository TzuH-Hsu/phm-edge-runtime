// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

enum class InstalledPackageState : std::uint8_t {
  trusted,
  damaged,    // this copy is not what was installed; the release itself is not at fault
  untrusted,  // the copy is unchanged, but the current trust data does not accept it
};

// Verifies the bytes of an installed package: manifest, signature and files. An
// error means that it could not be read now, which says nothing about it.
using InstalledPackageCheck = std::function<Expected<InstalledPackageState>(
    const DirectoryChannel& channel, const PackageRef& package)>;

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

// An installed package that must not run, and the result recorded for it.
struct PackageRejection {
  std::string channel;
  PackageRef package;
  ResultCode code;

  friend bool operator==(const PackageRejection&, const PackageRejection&) = default;
};

struct CoordinatorReport {
  // NOLINTBEGIN(readability-redundant-member-init)
  std::vector<ChannelMove> moves{};             // in the order they were made
  std::vector<PackageRejection> rejections{};   // damaged or untrusted installed packages
  std::vector<compat::FailedField> failures{};  // of the combination found; for the log
  std::vector<std::string> refused{};    // channels whose package keeps the application stopped
  bool application_running = false;      // started, restarted, signalled or already running
  std::optional<Error> cleanup_error{};  // a rejected or failed package could not be deleted
  // NOLINTEND(readability-redundant-member-init)
};

// Completes switches and rolls back the application and model channels, so that
// the application only runs with verified packages that work together.
//
// Every operation is recorded in the state file before `current` changes and
// completed there afterwards. After an error or a restart, ensure_compatible()
// finishes it without a second result. An installed package is verified in the
// same call before `current` moves to it and before the application starts with
// it. A damaged one is recorded as rejected_manifest with the detail
// "local_copy", an untrusted one as rejected_signature and blocked; both are
// deleted.
//
// The image is not moved here. Not thread-safe: the thread that owns the
// channels calls it.
class SwitchCoordinator {
 public:
  SwitchCoordinator(CoordinatorSettings settings, CoordinatorDependencies dependencies);

  // Installs a staged package, verifies the installed copy, switches to it,
  // enters the trial, then does what ensure_compatible() does. The channel's
  // record must be `switching` with this target. Its failure_count stays as it
  // is. A model package is announced with the reload signal, an application
  // package with a restart. A package in `rejections` was not switched to.
  [[nodiscard]] Expected<CoordinatorReport> complete_switch(std::string_view channel,
                                                            const PackageRef& staged);

  // Returns the channel to its safe package, or to another retained one when
  // the safe one is rejected. Records `reason` for the package it leaves, blocks
  // that package and deletes it, then does what ensure_compatible() does. When no
  // package is left to return to, the application is stopped. Without an
  // artifact ID there is nothing to block, and the package stays until the next
  // confirmation.
  // rolled_back_load only accepts a package that was safe before. Without one,
  // the current package stays and the result is not_found.
  // invalid_argument: `reason` is not rolled_back_health, rolled_back_boot,
  // rolled_back_manual or rolled_back_load. not_found: the current package is
  // the safe one, or nothing is installed.
  [[nodiscard]] Expected<CoordinatorReport> roll_back(std::string_view channel, ResultCode reason);

  // Finishes recorded rollbacks, and switches whose link already moved. Then
  // checks the current packages. If one is rejected or they do not work
  // together, moves channels to the last combination that was safe, else one
  // channel to its highest version that works, with rolled_back_dependency. If
  // nothing works, moves nothing, stops the application and records
  // rejected_incompatible once for each channel that fails the check. Otherwise
  // it starts the application, or restarts it when a package changed.
  [[nodiscard]] Expected<CoordinatorReport> ensure_compatible();

  // Call after `confirmed`, the current package, was recorded as safe. Records
  // the combination when every channel is safe, and deletes all packages of the
  // channel except `confirmed` and the one before it. Returns the deleted ones.
  // After a change of the release name it keeps every package with another name
  // when it cannot tell which one came before.
  [[nodiscard]] Expected<std::vector<PackageRef>> on_confirmed(std::string_view channel,
                                                               const PackageRef& confirmed);

 private:
  // Of one public call.
  struct Turn {
    CoordinatorReport report;
    // False: rejected in this call.
    std::map<std::pair<std::string, PackageRef>, bool> verified;
  };

  [[nodiscard]] DirectoryChannel* find(std::string_view name) const;
  [[nodiscard]] const state::ChannelRecord* record_of(std::string_view name) const;
  [[nodiscard]] Expected<PackageCombination> running_packages() const;
  // False while a changed `current` waits for a restart or a signal.
  [[nodiscard]] bool is_application_told() const;

  // False: the package was rejected and that is recorded.
  [[nodiscard]] Expected<bool> verify(Turn& turn, DirectoryChannel& channel,
                                      const PackageRef& package);
  [[nodiscard]] Expected<Done> reject(Turn& turn, DirectoryChannel& channel,
                                      const PackageRef& package, InstalledPackageState state) const;

  // Verifies an installed package and points `current` at it. False: rejected.
  [[nodiscard]] Expected<bool> select(Turn& turn, DirectoryChannel& channel,
                                      const PackageRef& package);
  [[nodiscard]] static Expected<Done> sync_current(DirectoryChannel& channel,
                                                   const PackageRef& package);

  // The package to return to, without `excluded`: the safe one, the one of the
  // last safe combination, then the others from the highest version. After a
  // load failure, only the first two.
  [[nodiscard]] Expected<std::optional<PackageRef>> choose(Turn& turn, DirectoryChannel& channel,
                                                           const PackageRef& excluded,
                                                           ResultCode reason);
  [[nodiscard]] Expected<std::vector<PackageRef>> safe_packages(
      const DirectoryChannel& channel) const;
  [[nodiscard]] Expected<PackageCombination> last_safe_combination(
      Turn& turn, const PackageCombination& running, std::string_view fixed);
  // Empty when no installed combination works. `fixed` names the channel that
  // stays, `unfit` those that must not stay.
  [[nodiscard]] Expected<std::optional<PackageCombination>> find_combination(
      Turn& turn, const PackageCombination& running, std::string_view fixed,
      const std::vector<std::string>& unfit);

  // Enters the trial of each recorded switch whose link has moved.
  [[nodiscard]] Expected<Done> finish_switches();

  [[nodiscard]] Expected<Done> begin_rollback(Turn& turn, DirectoryChannel& channel,
                                              ResultCode reason);
  [[nodiscard]] Expected<Done> replace_dependency_reason(const std::string& channel,
                                                         ResultCode reason) const;
  [[nodiscard]] Expected<Done> record_rollbacks(const PackageCombination& running,
                                                const PackageCombination& wanted,
                                                ResultCode code) const;
  // The current package failed and there is no package to return to.
  [[nodiscard]] Expected<Done> record_failure(const DirectoryChannel& channel,
                                              ResultCode reason) const;
  [[nodiscard]] Expected<Done> forget_rollback(const std::string& channel) const;
  [[nodiscard]] Expected<Done> finish_rollbacks(Turn& turn);
  [[nodiscard]] Expected<Done> finish_rollback(Turn& turn, DirectoryChannel& channel);
  // Points `current` at the recorded target, or at another package when that one
  // is rejected. Empty: no package is left.
  [[nodiscard]] Expected<std::optional<PackageRef>> select_target(Turn& turn,
                                                                  DirectoryChannel& channel,
                                                                  const PackageRef& from,
                                                                  const PackageRef& recorded,
                                                                  ResultCode code);
  [[nodiscard]] Expected<Done> commit_rollback(Turn& turn, DirectoryChannel& channel,
                                               const ChannelMove& move);

  void delete_failed_packages(Turn& turn);
  // The channels whose current package failed or is rejected.
  [[nodiscard]] Expected<std::vector<std::string>> unfit_channels(Turn& turn);
  [[nodiscard]] Expected<CoordinatorReport> settle(Turn turn, std::string_view fixed,
                                                   bool signal_is_enough);
  [[nodiscard]] Expected<CoordinatorReport> refuse(CoordinatorReport report,
                                                   const std::vector<std::string>& unfit) const;
  [[nodiscard]] Expected<CoordinatorReport> release(CoordinatorReport report,
                                                    const PackageCombination& running,
                                                    bool signal_is_enough);
  [[nodiscard]] Expected<Done> run_application(bool signal_is_enough) const;

  CoordinatorSettings settings_;
  CoordinatorDependencies dependencies_;
};

}  // namespace phm::runtime::channel
