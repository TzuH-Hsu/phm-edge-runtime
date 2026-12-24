// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/switch_coordinator.hpp"

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

#include "channel/coordinator_state.hpp"
#include "phm/runtime/state/blocklist.hpp"
#include "phm/runtime/state/result_log.hpp"

namespace phm::runtime::channel {
namespace {

using state::ChannelRecord;
using state::ChannelState;
using state::StateDocument;

bool contains(const std::vector<std::string>& names, std::string_view name) {
  return std::ranges::find(names, name) != names.end();
}

Unexpected<Error> unknown_channel(std::string_view channel) {
  return make_error(Errc::invalid_argument, "not a directory channel: " + std::string{channel});
}

}  // namespace

SwitchCoordinator::SwitchCoordinator(CoordinatorSettings settings,
                                     CoordinatorDependencies dependencies)
    : settings_{std::move(settings)}, dependencies_{std::move(dependencies)} {
  // Channels that the order does not name come last.
  std::ranges::stable_sort(dependencies_.channels, {}, [&](const DirectoryChannel& channel) {
    return std::ranges::distance(settings_.channel_order.begin(),
                                 std::ranges::find(settings_.channel_order, channel.name()));
  });
}

Expected<CoordinatorReport> SwitchCoordinator::complete_switch(std::string_view channel,
                                                               const PackageRef& staged) {
  auto* const directory = find(channel);
  const auto* const record = record_of(channel);
  if (directory == nullptr || record == nullptr) {
    return unknown_channel(channel);
  }
  if (record->state != ChannelState::switching || record->pending_rollback ||
      !matches(record->target, record->target_name, staged)) {
    return make_error(Errc::invalid_argument, "channel " + std::string{channel} +
                                                  " is not recorded as switching to " +
                                                  staged.directory_name());
  }
  // A restart that another channel still waits for is not replaced by a signal.
  const bool signal_is_enough = directory->kind() == ChannelKind::model && is_application_told();
  Turn turn;
  const auto running = directory->running_package();
  if (!running) {
    return Unexpected{running.error()};
  }
  if (running.value() != staged) {
    if (const auto installed = directory->install(staged); !installed) {
      return Unexpected{installed.error()};
    }
    // The staged copy can be gone since an earlier attempt, so the installed one counts.
    const auto selected = select(turn, *directory, staged);
    if (!selected) {
      return Unexpected{selected.error()};
    }
    if (!selected.value()) {
      return settle(std::move(turn), {}, false);
    }
  }
  if (const auto finished = finish_switches(); !finished) {
    return Unexpected{finished.error()};
  }
  return settle(std::move(turn), {}, signal_is_enough);
}

Expected<CoordinatorReport> SwitchCoordinator::roll_back(std::string_view channel,
                                                         ResultCode reason) {
  auto* const directory = find(channel);
  const auto* const record = record_of(channel);
  if (directory == nullptr || record == nullptr) {
    return unknown_channel(channel);
  }
  if (!is_rollback_reason(reason)) {
    return make_error(Errc::invalid_argument,
                      "not a rollback reason: " + std::string{to_string(reason)});
  }
  const bool was_told = is_application_told();
  Turn turn;
  if (const auto begun = record->pending_rollback
                             ? replace_dependency_reason(directory->name(), reason)
                             : begin_rollback(turn, *directory, reason);
      !begun) {
    return Unexpected{begun.error()};
  }
  if (const auto finished = finish_rollbacks(turn); !finished) {
    return Unexpected{finished.error()};
  }
  // The application reported the load failure, so it runs and can take the signal.
  const bool signal_is_enough =
      reason == ResultCode::rolled_back_load && directory->kind() == ChannelKind::model &&
      was_told && std::ranges::all_of(turn.report.moves, [&](const ChannelMove& move) {
        return move.channel == channel;
      });
  return settle(std::move(turn), channel, signal_is_enough);
}

Expected<CoordinatorReport> SwitchCoordinator::ensure_compatible() {
  Turn turn;
  if (const auto finished = finish_rollbacks(turn); !finished) {
    return Unexpected{finished.error()};
  }
  if (const auto finished = finish_switches(); !finished) {
    return Unexpected{finished.error()};
  }
  return settle(std::move(turn), {}, false);
}

Expected<std::vector<PackageRef>> SwitchCoordinator::on_confirmed(std::string_view channel,
                                                                  const PackageRef& confirmed) {
  auto* const directory = find(channel);
  const auto* const record = record_of(channel);
  if (directory == nullptr || record == nullptr) {
    return unknown_channel(channel);
  }
  auto& store = dependencies_.store.get();
  const auto running = directory->running_package();
  const auto retained = directory->retained_packages();
  if (!running || !retained) {
    return Unexpected{!running ? running.error() : retained.error()};
  }
  if (running.value() != confirmed || !matches(record->safe, record->safe_name, confirmed)) {
    return make_error(Errc::invalid_argument,
                      confirmed.directory_name() + " is not the current, safe package");
  }
  // Versions compare only within one release name. After a change of the name,
  // the package before it is the one of the last safe combination. That can be
  // `confirmed` already, and then nothing tells the others apart.
  const auto same_name = std::ranges::find_if(retained.value(), [&](const PackageRef& package) {
    return package.name == confirmed.name && package.version < confirmed.version &&
           !has_failed(store.document(), channel, package);
  });
  const auto previous = same_name != retained.value().end()
                            ? std::optional{*same_name}
                            : last_all_safe(store.document(), channel, retained.value());
  const bool is_previous_unknown = !previous || previous == confirmed;
  std::vector<PackageRef> unneeded;
  std::ranges::copy_if(retained.value(), std::back_inserter(unneeded), [&](const auto& package) {
    const bool may_be_previous = is_previous_unknown && package.name != confirmed.name &&
                                 !has_failed(store.document(), channel, package);
    return package != confirmed && package != previous && !may_be_previous;
  });

  const auto written = store.update([](const StateDocument& current) -> Expected<StateDocument> {
    return with_all_safe(current);
  });
  if (!written) {
    return Unexpected{written.error()};
  }
  for (const auto& package : unneeded) {
    if (const auto removed = directory->remove(package); !removed) {
      return Unexpected{removed.error()};
    }
  }
  return unneeded;
}

DirectoryChannel* SwitchCoordinator::find(std::string_view name) const {
  const auto found =
      std::ranges::find_if(dependencies_.channels,
                           [&](const DirectoryChannel& channel) { return channel.name() == name; });
  return found == dependencies_.channels.end() ? nullptr : &found->get();
}

const ChannelRecord* SwitchCoordinator::record_of(std::string_view name) const {
  const auto& channels = dependencies_.store.get().document().channels;
  const auto found = channels.find(name);
  return found == channels.end() ? nullptr : &found->second;
}

bool SwitchCoordinator::is_application_told() const {
  return std::ranges::none_of(dependencies_.store.get().document().channels | std::views::values,
                              &ChannelRecord::restart_pending);
}

Expected<PackageCombination> SwitchCoordinator::running_packages() const {
  PackageCombination packages;
  for (const DirectoryChannel& channel : dependencies_.channels) {
    auto running = channel.running_package();
    if (!running) {
      return Unexpected{running.error()};
    }
    packages.emplace(channel.name(), std::move(running).value());
  }
  return packages;
}

Expected<bool> SwitchCoordinator::verify(Turn& turn, DirectoryChannel& channel,
                                         const PackageRef& package) {
  const auto known = turn.verified.find({channel.name(), package});
  if (known != turn.verified.end()) {
    return known->second;
  }
  const auto state = dependencies_.verify_installed(channel, package);
  if (!state) {
    return Unexpected{state.error()};
  }
  if (state.value() == InstalledPackageState::trusted) {
    turn.verified.insert_or_assign({channel.name(), package}, true);
    return true;
  }
  if (const auto rejected = reject(turn, channel, package, state.value()); !rejected) {
    return Unexpected{rejected.error()};
  }
  return false;
}

Expected<Done> SwitchCoordinator::reject(Turn& turn, DirectoryChannel& channel,
                                         const PackageRef& package,
                                         InstalledPackageState state) const {
  const auto running = channel.running_package();
  if (!running) {
    return Unexpected{running.error()};
  }
  const bool is_current = running.value() == package;
  const bool is_damaged = state == InstalledPackageState::damaged;
  const auto code = is_damaged ? ResultCode::rejected_manifest : ResultCode::rejected_signature;
  const auto now = dependencies_.clock.get().wall_now();
  const auto written = dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        auto& record = next.channels[channel.name()];
        const auto artifact_id = artifact_id_of(record, package);
        if (is_current) {
          record = with_running(std::move(record), package);
          record.start_refused = code;
        }
        next = without_package(std::move(next), channel.name(), package);
        if (!is_damaged && !artifact_id.empty()) {
          next = state::Blocklist::add_for_result(std::move(next), channel.name(), artifact_id,
                                                  package.version, code, now);
        }
        return state::ResultLog::append(
            std::move(next),
            {.channel = channel.name(),
             .artifact_id = artifact_id,
             .version = package.version,
             .code = code,
             .detail = is_damaged ? std::optional<std::string>{"local_copy"} : std::nullopt},
            now);
      });
  if (!written) {
    return Unexpected{written.error()};
  }
  turn.verified.insert_or_assign({channel.name(), package}, false);
  turn.report.rejections.push_back({.channel = channel.name(), .package = package, .code = code});
  if (!is_current) {
    if (const auto removed = channel.remove(package); !removed) {
      turn.report.cleanup_error = removed.error();
    }
  }
  return Done{};
}

Expected<bool> SwitchCoordinator::select(Turn& turn, DirectoryChannel& channel,
                                         const PackageRef& package) {
  auto verified = verify(turn, channel, package);
  if (!verified || !verified.value()) {
    return verified;
  }
  const auto moved = channel.roll_back_to(package);
  if (moved) {
    return true;
  }
  if (moved.error().code == Errc::io_failed) {
    return Unexpected{moved.error()};
  }
  // The channel found a missing file or another size.
  if (const auto rejected = reject(turn, channel, package, InstalledPackageState::damaged);
      !rejected) {
    return Unexpected{rejected.error()};
  }
  return false;
}

Expected<std::vector<PackageRef>> SwitchCoordinator::safe_packages(
    const DirectoryChannel& channel) const {
  const auto retained = channel.retained_packages();
  if (!retained) {
    return Unexpected{retained.error()};
  }
  const auto& document = dependencies_.store.get().document();
  const auto* const record = record_of(channel.name());
  std::vector<PackageRef> packages;
  for (const auto& package :
       {record == nullptr ? std::nullopt
                          : find_retained(retained.value(), record->safe, record->safe_name),
        last_all_safe(document, channel.name(), retained.value())}) {
    // A frozen package ran safely on this device. Freezing stops new
    // installations and does not take a package out of service, so a rollback
    // may still return to it. One that failed here may not.
    if (package && block_of(document, channel.name(), *package) != Block::failed) {
      packages.push_back(*package);
    }
  }
  return packages;
}

Expected<std::optional<PackageRef>> SwitchCoordinator::choose(Turn& turn, DirectoryChannel& channel,
                                                              const PackageRef& excluded,
                                                              ResultCode reason) {
  auto candidates = safe_packages(channel);
  const auto retained = channel.retained_packages();
  if (!candidates || !retained) {
    return Unexpected{!candidates ? candidates.error() : retained.error()};
  }
  const auto& document = dependencies_.store.get().document();
  // The application still runs after a load failure, so a model that was never
  // confirmed is no improvement.
  if (reason != ResultCode::rolled_back_load) {
    std::ranges::copy_if(retained.value(), std::back_inserter(candidates.value()),
                         [&](const PackageRef& package) {
                           return block_of(document, channel.name(), package) == Block::none;
                         });
  }
  for (const auto& package : candidates.value()) {
    // A package that cannot be read now is not an alternative.
    if (const auto verified =
            package == excluded ? Expected<bool>{false} : verify(turn, channel, package);
        verified && verified.value()) {
      return std::optional{package};
    }
  }
  return std::optional<PackageRef>{};
}

Expected<PackageCombination> SwitchCoordinator::last_safe_combination(
    Turn& turn, const PackageCombination& running, std::string_view fixed) {
  auto combination = running;
  for (DirectoryChannel& channel : dependencies_.channels) {
    if (channel.name() == fixed) {
      continue;
    }
    const auto packages = safe_packages(channel);
    if (!packages) {
      return Unexpected{packages.error()};
    }
    for (const auto& package : packages.value() | std::views::reverse) {
      if (const auto verified = verify(turn, channel, package); verified && verified.value()) {
        combination[channel.name()] = package;
        break;
      }
    }
  }
  return combination;
}

Expected<std::optional<PackageCombination>> SwitchCoordinator::find_combination(
    Turn& turn, const PackageCombination& running, std::string_view fixed,
    const std::vector<std::string>& unfit) {
  const auto works = [&](const PackageCombination& packages) {
    if (std::ranges::any_of(unfit, [&](const std::string& name) {
          return packages.find(name)->second == running.find(name)->second;
        })) {
      return false;
    }
    // A candidate whose manifest cannot be read is not a candidate.
    const auto report = dependencies_.combination_check.get().check(packages);
    return report && report.value().compatible;
  };
  const auto kept = contains(unfit, fixed) ? std::string_view{} : fixed;
  auto base = last_safe_combination(turn, running, kept);
  if (!base) {
    return Unexpected{base.error()};
  }
  if (works(base.value())) {
    return std::optional{std::move(base).value()};
  }
  for (DirectoryChannel& channel : dependencies_.channels) {
    if (channel.name() == kept) {
      continue;
    }
    const auto retained = channel.retained_packages();
    if (!retained) {
      return Unexpected{retained.error()};
    }
    for (const auto& package : retained.value()) {
      auto candidate = base.value();
      candidate[channel.name()] = package;
      if (block_of(dependencies_.store.get().document(), channel.name(), package) != Block::none ||
          !works(candidate)) {
        continue;
      }
      if (const auto verified = verify(turn, channel, package); verified && verified.value()) {
        return std::optional{std::move(candidate)};
      }
    }
  }
  return std::optional<PackageCombination>{};
}

void SwitchCoordinator::delete_failed_packages(Turn& turn) {
  const auto& document = dependencies_.store.get().document();
  for (DirectoryChannel& channel : dependencies_.channels) {
    const auto running = channel.running_package();
    const auto retained = channel.retained_packages();
    if (!running || !retained) {
      turn.report.cleanup_error = !running ? running.error() : retained.error();
      continue;
    }
    for (const auto& package : retained.value()) {
      if (package == running.value() || !has_failed(document, channel.name(), package)) {
        continue;
      }
      if (const auto removed = channel.remove(package); !removed) {
        turn.report.cleanup_error = removed.error();
      }
    }
  }
}

Expected<std::vector<std::string>> SwitchCoordinator::unfit_channels(Turn& turn) {
  std::vector<std::string> unfit;
  for (DirectoryChannel& channel : dependencies_.channels) {
    const auto running = channel.running_package();
    if (!running) {
      return Unexpected{running.error()};
    }
    if (!running.value()) {
      continue;
    }
    const auto* const record = record_of(channel.name());
    bool fits = (record == nullptr || !is_condemned(*record)) &&
                !has_failed(dependencies_.store.get().document(), channel.name(), *running.value());
    if (fits) {
      const auto verified = verify(turn, channel, *running.value());
      if (!verified) {
        return Unexpected{verified.error()};
      }
      fits = verified.value();
    }
    if (!fits) {
      unfit.push_back(channel.name());
    }
  }
  return unfit;
}

Expected<CoordinatorReport> SwitchCoordinator::settle(Turn turn, std::string_view fixed,
                                                      bool signal_is_enough) {
  delete_failed_packages(turn);
  const auto unfit = unfit_channels(turn);
  const auto running = running_packages();
  if (!unfit || !running) {
    return Unexpected{!unfit ? unfit.error() : running.error()};
  }
  if (unfit.value().empty()) {
    const auto checked = dependencies_.combination_check.get().check(running.value());
    if (!checked) {
      return Unexpected{checked.error()};
    }
    if (checked.value().compatible) {
      return release(std::move(turn.report), running.value(), signal_is_enough);
    }
    turn.report.failures = checked.value().failures;
  }
  const auto wanted = find_combination(turn, running.value(), fixed, unfit.value());
  if (!wanted) {
    return Unexpected{wanted.error()};
  }
  if (!wanted.value()) {
    return refuse(std::move(turn.report), unfit.value());
  }
  if (const auto recorded =
          record_rollbacks(running.value(), *wanted.value(), ResultCode::rolled_back_dependency);
      !recorded) {
    return Unexpected{recorded.error()};
  }
  if (const auto finished = finish_rollbacks(turn); !finished) {
    return Unexpected{finished.error()};
  }
  const auto reached = running_packages();
  if (!reached) {
    return Unexpected{reached.error()};
  }
  if (reached.value() != *wanted.value()) {
    return make_error(Errc::io_failed, "an installed package changed during the rollback");
  }
  return release(std::move(turn.report), reached.value(), false);
}

Expected<CoordinatorReport> SwitchCoordinator::refuse(CoordinatorReport report,
                                                      const std::vector<std::string>& unfit) const {
  if (const auto stopped = dependencies_.services.get().stop(settings_.application_unit);
      !stopped) {
    return Unexpected{stopped.error()};
  }
  report.refused = unfit;
  for (const auto& failure : report.failures) {
    if (!contains(report.refused, failure.channel)) {
      report.refused.push_back(failure.channel);
    }
  }
  const auto now = dependencies_.clock.get().wall_now();
  const auto written = dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        for (const auto& name : report.refused) {
          auto& record = next.channels[name];
          if (record.start_refused || contains(unfit, name)) {
            continue;
          }
          record.start_refused = ResultCode::rejected_incompatible;
          auto logged = with_result(std::move(next), name, ResultCode::rejected_incompatible, now);
          if (!logged) {
            return logged;
          }
          next = std::move(logged).value();
        }
        return next;
      });
  if (!written) {
    return Unexpected{written.error()};
  }
  return report;
}

Expected<CoordinatorReport> SwitchCoordinator::release(CoordinatorReport report,
                                                       const PackageCombination& running,
                                                       bool signal_is_enough) {
  const bool is_missing =
      std::ranges::any_of(dependencies_.channels, [&](const DirectoryChannel& channel) {
        return channel.kind() == ChannelKind::application && !running.find(channel.name())->second;
      });
  if (!is_missing) {
    if (const auto ran = run_application(signal_is_enough); !ran) {
      return Unexpected{ran.error()};
    }
    report.application_running = true;
  }
  const auto written =
      dependencies_.store.get().update([](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        for (auto& record : next.channels | std::views::values) {
          record.restart_pending = false;
          record.start_refused.reset();
        }
        return with_all_safe(std::move(next));
      });
  if (!written) {
    return Unexpected{written.error()};
  }
  return report;
}

Expected<Done> SwitchCoordinator::run_application(bool signal_is_enough) const {
  auto& services = dependencies_.services.get();
  const auto& unit = settings_.application_unit;
  const bool changed = !is_application_told();
  if (changed && !signal_is_enough) {
    return services.restart(unit);
  }
  const auto status = services.status(unit);
  if (!status) {
    return Unexpected{status.error()};
  }
  switch (status.value().active_state) {
    case service::ActiveState::active:
    case service::ActiveState::reloading:
    case service::ActiveState::refreshing:
      return changed ? services.send_signal(unit, settings_.model_reload_signal)
                     : Expected<Done>{Done{}};
    case service::ActiveState::activating:
      // It may have read the old package already.
      return changed ? services.restart(unit) : Expected<Done>{Done{}};
    case service::ActiveState::inactive:
    case service::ActiveState::failed:
    case service::ActiveState::deactivating:
    case service::ActiveState::maintenance:
      return services.start(unit);
  }
  return Done{};
}

}  // namespace phm::runtime::channel
