// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/switch_coordinator.hpp"

#include <algorithm>
#include <ranges>
#include <utility>

#include "phm/runtime/state/blocklist.hpp"
#include "phm/runtime/state/result_log.hpp"

namespace phm::runtime::channel {
namespace {

using state::ChannelRecord;
using state::ChannelState;
using state::StateDocument;

bool is_rollback_reason(ResultCode code) {
  return code == ResultCode::rolled_back_health || code == ResultCode::rolled_back_boot ||
         code == ResultCode::rolled_back_manual || code == ResultCode::rolled_back_load;
}

// Records written before release names were kept have only a version.
bool matches(const std::optional<Version>& version, const std::optional<std::string>& name,
             const PackageRef& package) {
  return version == package.version && (!name || *name == package.name);
}

bool same_package(const std::optional<Version>& left, const std::optional<std::string>& left_name,
                  const std::optional<Version>& right,
                  const std::optional<std::string>& right_name) {
  return left == right && (!left_name || !right_name || left_name == right_name);
}

std::optional<PackageRef> find_retained(const std::vector<PackageRef>& retained,
                                        const std::optional<Version>& version,
                                        const std::optional<std::string>& name) {
  const auto is_match = [&](const PackageRef& package) { return matches(version, name, package); };
  const auto found = std::ranges::find_if(retained, is_match);
  // Without a name, a version that two packages share identifies neither.
  if (found == retained.end() || std::ranges::count_if(retained, is_match) != 1) {
    return std::nullopt;
  }
  return *found;
}

// A failed package can be left behind when its deletion was interrupted. Its
// directory does not tell its artifact ID, so the version decides.
bool is_blocked(const StateDocument& document, std::string_view channel,
                const PackageRef& package) {
  return std::ranges::any_of(document.blocklist, [&](const state::BlocklistEntry& entry) {
    return entry.channel == channel && entry.version == package.version;
  });
}

std::optional<PackageRef> last_all_safe(const StateDocument& document, std::string_view channel,
                                        const std::vector<PackageRef>& retained) {
  const auto version = document.last_all_safe.find(channel);
  if (version == document.last_all_safe.end()) {
    return std::nullopt;
  }
  const auto name = document.last_all_safe_names.find(channel);
  return find_retained(
      retained, version->second,
      name == document.last_all_safe_names.end() ? std::nullopt : std::optional{name->second});
}

// The link decides what is current: a switch may have ended after the rename.
ChannelRecord with_running(ChannelRecord record, const PackageRef& running) {
  if (record.state == ChannelState::switching &&
      matches(record.target, record.target_name, running)) {
    record.current_artifact_id = record.target_artifact_id;
  } else if (!matches(record.current, record.current_name, running)) {
    record.current_artifact_id.reset();
  }
  record.current = running.version;
  record.current_name = running.name;
  return record;
}

ChannelRecord with_new_current(ChannelRecord record, const PackageRef& package,
                               std::optional<std::string> artifact_id, ChannelState state) {
  record.state = state;
  record.current = package.version;
  record.current_name = package.name;
  record.current_artifact_id = std::move(artifact_id);
  record.target.reset();
  record.target_name.reset();
  record.target_artifact_id.reset();
  record.trial_started_at.reset();
  record.applied_at.reset();
  record.boot_health_passed = false;
  record.pending_rollback.reset();
  record.restart_pending = true;
  record.start_refused.reset();
  return record;
}

bool is_safe(const ChannelRecord& record) {
  return !record.start_refused &&
         same_package(record.current, record.current_name, record.safe, record.safe_name);
}

StateDocument with_all_safe(StateDocument document) {
  if (!std::ranges::all_of(document.channels | std::views::values, is_safe)) {
    return document;
  }
  document.last_all_safe.clear();
  document.last_all_safe_names.clear();
  for (const auto& [name, record] : document.channels) {
    document.last_all_safe.emplace(name, record.current);
    if (record.current_name) {
      document.last_all_safe_names.emplace(name, *record.current_name);
    }
  }
  return document;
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
  if (directory == nullptr) {
    return unknown_channel(channel);
  }
  const auto& document = dependencies_.store.get().document();
  const auto record = document.channels.find(channel);
  if (record == document.channels.end() || record->second.state != ChannelState::switching ||
      record->second.pending_rollback ||
      !matches(record->second.target, record->second.target_name, staged)) {
    return make_error(Errc::invalid_argument, "channel " + std::string{channel} +
                                                  " is not recorded as switching to " +
                                                  staged.directory_name());
  }
  // A restart that another channel still waits for is not replaced by a signal.
  const bool signal_is_enough =
      directory->kind() == ChannelKind::model &&
      std::ranges::none_of(document.channels | std::views::values, &ChannelRecord::restart_pending);
  if (const auto switched = directory->switch_to(staged); !switched) {
    return Unexpected{switched.error()};
  }
  const auto written = dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        auto& entry = next.channels[directory->name()];
        entry = with_new_current(entry, staged, entry.target_artifact_id, ChannelState::trial);
        return next;
      });
  if (!written) {
    return Unexpected{written.error()};
  }
  return settle({}, {}, signal_is_enough);
}

Expected<CoordinatorReport> SwitchCoordinator::roll_back(std::string_view channel,
                                                         ResultCode reason) {
  const auto* const directory = find(channel);
  if (directory == nullptr) {
    return unknown_channel(channel);
  }
  if (!is_rollback_reason(reason)) {
    return make_error(Errc::invalid_argument,
                      "not a rollback reason: " + std::string{to_string(reason)});
  }
  const auto& document = dependencies_.store.get().document();
  const auto entry = document.channels.find(channel);
  if (entry == document.channels.end()) {
    return unknown_channel(channel);
  }
  if (!entry->second.pending_rollback) {
    const auto running = running_packages();
    const auto retained = directory->retained_packages();
    if (!running || !retained) {
      return Unexpected{!running ? running.error() : retained.error()};
    }
    const auto safe = find_retained(retained.value(), entry->second.safe, entry->second.safe_name);
    const auto& from = running.value().find(channel)->second;
    if (!from || !safe || *safe == *from) {
      return make_error(Errc::not_found,
                        "channel " + std::string{channel} + " has no other safe package");
    }
    auto wanted = running.value();
    wanted.find(channel)->second = safe;
    if (const auto recorded = record_rollbacks(running.value(), wanted, reason); !recorded) {
      return Unexpected{recorded.error()};
    }
  }
  CoordinatorReport report;
  if (const auto finished = finish_rollbacks(report); !finished) {
    return Unexpected{finished.error()};
  }
  return settle(std::move(report), channel, false);
}

Expected<CoordinatorReport> SwitchCoordinator::ensure_compatible() {
  CoordinatorReport report;
  if (const auto finished = finish_rollbacks(report); !finished) {
    return Unexpected{finished.error()};
  }
  return settle(std::move(report), {}, false);
}

Expected<std::vector<PackageRef>> SwitchCoordinator::on_confirmed(std::string_view channel,
                                                                  const PackageRef& confirmed) {
  auto* const directory = find(channel);
  if (directory == nullptr) {
    return unknown_channel(channel);
  }
  auto& store = dependencies_.store.get();
  const auto record = store.document().channels.find(channel);
  const auto running = directory->running_package();
  const auto retained = directory->retained_packages();
  if (!running || !retained) {
    return Unexpected{!running ? running.error() : retained.error()};
  }
  if (record == store.document().channels.end() || running.value() != confirmed ||
      !matches(record->second.safe, record->second.safe_name, confirmed)) {
    return make_error(Errc::invalid_argument,
                      confirmed.directory_name() + " is not the current, safe package");
  }
  // Versions compare only within one release name. After a change of the name,
  // the package before it is the one of the last safe combination.
  const auto same_name = std::ranges::find_if(retained.value(), [&](const PackageRef& package) {
    return package.name == confirmed.name && package.version < confirmed.version &&
           !is_blocked(store.document(), channel, package);
  });
  const auto previous = same_name != retained.value().end()
                            ? std::optional{*same_name}
                            : last_all_safe(store.document(), channel, retained.value());

  const auto written =
      store.update([](const StateDocument& current) -> Expected<StateDocument> {
        return with_all_safe(current);
      });
  if (!written) {
    return Unexpected{written.error()};
  }
  std::vector<PackageRef> deleted;
  for (const auto& package : retained.value()) {
    if (package == confirmed || package == previous) {
      continue;
    }
    if (const auto removed = directory->remove(package); !removed) {
      return Unexpected{removed.error()};
    }
    deleted.push_back(package);
  }
  return deleted;
}

DirectoryChannel* SwitchCoordinator::find(std::string_view name) const {
  const auto found =
      std::ranges::find(dependencies_.channels, name,
                        [](const DirectoryChannel& channel) -> const std::string& {
                          return channel.name();
                        });
  return found == dependencies_.channels.end() ? nullptr : &found->get();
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

bool SwitchCoordinator::usable(const DirectoryChannel& channel, const PackageRef& package) const {
  return dependencies_.verify_installed(channel, package).has_value();
}

Expected<std::optional<PackageRef>> SwitchCoordinator::preferred(
    const DirectoryChannel& channel) const {
  const auto retained = channel.retained_packages();
  if (!retained) {
    return Unexpected{retained.error()};
  }
  const auto& document = dependencies_.store.get().document();
  auto package = last_all_safe(document, channel.name(), retained.value());
  if (!package || !usable(channel, *package)) {
    const auto record = document.channels.find(channel.name());
    package = record == document.channels.end()
                  ? std::nullopt
                  : find_retained(retained.value(), record->second.safe, record->second.safe_name);
  }
  return package && usable(channel, *package) ? package : std::nullopt;
}

Expected<std::optional<PackageCombination>> SwitchCoordinator::find_combination(
    const PackageCombination& running, std::string_view fixed) const {
  // A candidate whose manifest cannot be read is not a candidate.
  const auto works = [&](const PackageCombination& packages) {
    const auto report = dependencies_.combination_check.get().check(packages);
    return report && report.value().compatible;
  };
  auto base = running;
  for (const DirectoryChannel& channel : dependencies_.channels) {
    if (channel.name() == fixed) {
      continue;
    }
    auto package = preferred(channel);
    if (!package) {
      return Unexpected{package.error()};
    }
    if (package.value()) {
      base[channel.name()] = std::move(package).value();
    }
  }
  if (works(base)) {
    return std::optional{std::move(base)};
  }
  const auto& document = dependencies_.store.get().document();
  for (const DirectoryChannel& channel : dependencies_.channels) {
    if (channel.name() == fixed) {
      continue;
    }
    const auto retained = channel.retained_packages();
    if (!retained) {
      return Unexpected{retained.error()};
    }
    for (const auto& package : retained.value()) {
      auto candidate = base;
      candidate[channel.name()] = package;
      if (!is_blocked(document, channel.name(), package) && works(candidate) &&
          usable(channel, package)) {
        return std::optional{std::move(candidate)};
      }
    }
  }
  return std::optional<PackageCombination>{};
}

Expected<Done> SwitchCoordinator::record_rollbacks(const PackageCombination& running,
                                                   const PackageCombination& wanted,
                                                   ResultCode code) {
  std::vector<std::pair<std::string, PackageRef>> targets;
  for (const auto& [name, package] : wanted) {
    if (!package || package == running.find(name)->second) {
      continue;
    }
    if (auto valid = dependencies_.verify_installed(*find(name), *package); !valid) {
      return valid;
    }
    targets.emplace_back(name, *package);
  }
  const auto written = dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        for (const auto& [name, package] : targets) {
          auto& record = next.channels[name];
          if (const auto& from = running.find(name)->second) {
            record = with_running(record, *from);
          }
          record.pending_rollback = state::DirectoryRollback{
              .name = package.name, .version = package.version, .code = code, .unknown = {}};
        }
        return next;
      });
  return written ? Expected<Done>{Done{}} : Unexpected{written.error()};
}

Expected<Done> SwitchCoordinator::finish_rollbacks(CoordinatorReport& report) {
  for (DirectoryChannel& channel : dependencies_.channels) {
    // A copy: finishing one channel replaces the document.
    const auto channels = dependencies_.store.get().document().channels;
    const auto record = channels.find(channel.name());
    if (record == channels.end() || !record->second.pending_rollback) {
      continue;
    }
    if (auto finished = finish_rollback(channel, record->second, report); !finished) {
      return finished;
    }
  }
  return Done{};
}

Expected<Done> SwitchCoordinator::finish_rollback(DirectoryChannel& channel,
                                                  const ChannelRecord& record,
                                                  CoordinatorReport& report) {
  if (!record.pending_rollback) {
    return Done{};
  }
  const auto& rollback = *record.pending_rollback;
  const PackageRef to{.name = rollback.name, .version = rollback.version};
  const PackageRef from{.name = record.current_name.value_or(""),
                        .version = record.current.value_or(Version{})};
  if (auto moved = channel.roll_back_to(to); !moved) {
    return moved;
  }
  const auto artifact_id = record.current_artifact_id.value_or("");
  const auto now = dependencies_.clock.get().wall_now();
  const auto written = dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        auto& entry = next.channels[channel.name()];
        const bool safe = matches(entry.safe, entry.safe_name, to);
        entry = with_new_current(entry, to, safe ? entry.safe_artifact_id : std::nullopt,
                                 safe ? ChannelState::confirmed : ChannelState::trial);
        entry.failure_count = 0;
        if (!artifact_id.empty()) {
          next = state::Blocklist::add_for_result(std::move(next), channel.name(), artifact_id,
                                                  from.version, rollback.code, now);
        }
        return state::ResultLog::append(std::move(next),
                                        {.channel = channel.name(),
                                         .artifact_id = artifact_id,
                                         .version = from.version,
                                         .code = rollback.code},
                                        now);
      });
  if (!written) {
    return Unexpected{written.error()};
  }
  report.moves.push_back(
      {.channel = channel.name(), .from = from, .to = to, .code = rollback.code});
  if (state::Blocklist::blocks(rollback.code) && !artifact_id.empty()) {
    // The rollback is complete. The next confirmation deletes what stays here.
    if (const auto removed = channel.remove(from); !removed) {
      report.cleanup_error = removed.error();
    }
  }
  return Done{};
}

Expected<CoordinatorReport> SwitchCoordinator::settle(CoordinatorReport report,
                                                      std::string_view fixed,
                                                      bool signal_is_enough) {
  auto running = running_packages();
  if (!running) {
    return Unexpected{running.error()};
  }
  const auto checked = dependencies_.combination_check.get().check(running.value());
  if (!checked) {
    return Unexpected{checked.error()};
  }
  if (checked.value().compatible) {
    return release(std::move(report), running.value(), signal_is_enough);
  }
  report.failures = checked.value().failures;
  const auto wanted = find_combination(running.value(), fixed);
  if (!wanted) {
    return Unexpected{wanted.error()};
  }
  if (!wanted.value()) {
    return refuse(std::move(report));
  }
  if (const auto recorded = record_rollbacks(running.value(), *wanted.value(),
                                             ResultCode::rolled_back_dependency);
      !recorded) {
    return Unexpected{recorded.error()};
  }
  if (const auto finished = finish_rollbacks(report); !finished) {
    return Unexpected{finished.error()};
  }
  return release(std::move(report), *wanted.value(), false);
}

Expected<CoordinatorReport> SwitchCoordinator::refuse(CoordinatorReport report) {
  if (const auto stopped = dependencies_.services.get().stop(settings_.application_unit);
      !stopped) {
    return Unexpected{stopped.error()};
  }
  for (const auto& failure : report.failures) {
    if (std::ranges::find(report.refused, failure.channel) == report.refused.end()) {
      report.refused.push_back(failure.channel);
    }
  }
  const auto now = dependencies_.clock.get().wall_now();
  const auto written = dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        for (const auto& name : report.refused) {
          auto& record = next.channels[name];
          if (record.start_refused || !record.current) {
            continue;
          }
          record.start_refused = ResultCode::rejected_incompatible;
          auto logged = state::ResultLog::append(next,
                                                 {.channel = name,
                                                  .artifact_id = record.current_artifact_id.value_or(""),
                                                  .version = *record.current,
                                                  .code = ResultCode::rejected_incompatible},
                                                 now);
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
  const auto written = dependencies_.store.get().update(
      [](const StateDocument& current) -> Expected<StateDocument> {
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

Expected<Done> SwitchCoordinator::run_application(bool signal_is_enough) {
  auto& services = dependencies_.services.get();
  const auto& unit = settings_.application_unit;
  const bool changed =
      std::ranges::any_of(dependencies_.store.get().document().channels | std::views::values,
                          &ChannelRecord::restart_pending);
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
