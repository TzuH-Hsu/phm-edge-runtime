// SPDX-License-Identifier: Apache-2.0
// The steps of the switch coordinator that record an operation and finish it.
#include <utility>

#include "channel/coordinator_state.hpp"
#include "phm/runtime/channel/switch_coordinator.hpp"

namespace phm::runtime::channel {
namespace {

using state::ChannelState;
using state::StateDocument;

Expected<Done> done_or_error(const Expected<StateDocument>& written) {
  return written ? Expected<Done>{Done{}} : Unexpected{written.error()};
}

}  // namespace

Expected<Done> SwitchCoordinator::finish_switches() {
  for (DirectoryChannel& channel : dependencies_.channels) {
    const auto* const record = record_of(channel.name());
    const auto running = channel.running_package();
    if (!running) {
      return Unexpected{running.error()};
    }
    if (record == nullptr || record->state != ChannelState::switching || record->pending_rollback ||
        !running.value() || !matches(record->target, record->target_name, *running.value())) {
      continue;
    }
    const auto& package = *running.value();
    if (auto synced = sync_current(channel, package); !synced) {
      return synced;
    }
    const auto written = dependencies_.store.get().update(
        [&](const StateDocument& current) -> Expected<StateDocument> {
          auto next = current;
          auto& entry = next.channels[channel.name()];
          const auto artifact_id = entry.target_artifact_id.value_or("");
          entry = with_new_current(std::move(entry), package, artifact_id, ChannelState::trial);
          return next;
        });
    if (!written) {
      return Unexpected{written.error()};
    }
  }
  return Done{};
}

Expected<Done> SwitchCoordinator::sync_current(DirectoryChannel& channel,
                                               const PackageRef& package) {
  // An earlier call may have stopped between the rename and its sync. When the
  // package itself is damaged, settle() rejects it after the switch is recorded.
  auto synced = channel.roll_back_to(package);
  return synced || synced.error().code == Errc::io_failed ? synced : Expected<Done>{Done{}};
}

Expected<Done> SwitchCoordinator::replace_dependency_reason(const std::string& channel,
                                                            ResultCode reason) const {
  return done_or_error(dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        auto& pending = next.channels[channel].pending_rollback;
        if (pending && pending->code == ResultCode::rolled_back_dependency) {
          pending->code = reason;
        }
        return next;
      }));
}

Expected<Done> SwitchCoordinator::begin_rollback(Turn& turn, DirectoryChannel& channel,
                                                 ResultCode reason) {
  const auto running = running_packages();
  if (!running) {
    return Unexpected{running.error()};
  }
  const auto& from = running.value().find(channel.name())->second;
  if (!from || is_safe(with_running(*record_of(channel.name()), *from))) {
    return make_error(Errc::not_found, "channel " + channel.name() + " has no other safe package");
  }
  const auto target = choose(turn, channel, *from, reason);
  if (!target) {
    return Unexpected{target.error()};
  }
  if (!target.value() && reason == ResultCode::rolled_back_load) {
    return make_error(Errc::not_found, "channel " + channel.name() + " has no usable safe package");
  }
  if (!target.value()) {
    return record_failure(channel, reason);
  }
  auto wanted = running.value();
  wanted.find(channel.name())->second = target.value();
  return record_rollbacks(running.value(), wanted, reason);
}

Expected<Done> SwitchCoordinator::record_rollbacks(const PackageCombination& running,
                                                   const PackageCombination& wanted,
                                                   ResultCode code) const {
  return done_or_error(dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        for (const auto& [name, package] : wanted) {
          const auto& from = running.find(name)->second;
          if (!package || package == from) {
            continue;
          }
          auto& record = next.channels[name];
          if (from) {
            record = with_running(std::move(record), *from);
          }
          record.pending_rollback = state::DirectoryRollback{
              .name = package->name, .version = package->version, .code = code, .unknown = {}};
        }
        return next;
      }));
}

Expected<Done> SwitchCoordinator::record_failure(const DirectoryChannel& channel,
                                                 ResultCode reason) const {
  const auto running = channel.running_package();
  if (!running) {
    return Unexpected{running.error()};
  }
  const auto now = dependencies_.clock.get().wall_now();
  return done_or_error(dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        auto& record = next.channels[channel.name()];
        record.pending_rollback.reset();
        if (is_condemned(record) || !running.value()) {
          return next;
        }
        record = with_running(std::move(record), *running.value());
        record.start_refused = reason;
        return with_result(std::move(next), channel.name(), reason, now);
      }));
}

Expected<Done> SwitchCoordinator::finish_rollbacks(Turn& turn) {
  for (DirectoryChannel& channel : dependencies_.channels) {
    const auto* const record = record_of(channel.name());
    if (record == nullptr || !record->pending_rollback) {
      continue;
    }
    if (auto finished = finish_rollback(turn, channel); !finished) {
      return finished;
    }
  }
  return Done{};
}

Expected<Done> SwitchCoordinator::finish_rollback(Turn& turn, DirectoryChannel& channel) {
  // A copy: every update replaces the document.
  const auto record = *record_of(channel.name());
  const auto running = channel.running_package();
  if (!record.pending_rollback || !running) {
    return running ? Expected<Done>{Done{}} : Unexpected{running.error()};
  }
  const auto code = record.pending_rollback->code;
  const PackageRef from{.name = record.current_name.value_or(""),
                        .version = record.current.value_or(Version{})};
  std::optional to{PackageRef{.name = record.pending_rollback->name,
                              .version = record.pending_rollback->version}};
  if (running.value() == to) {
    if (auto synced = sync_current(channel, *to); !synced) {
      return synced;
    }
  } else {
    auto selected = select_target(turn, channel, from, *to, code);
    if (!selected) {
      return Unexpected{selected.error()};
    }
    to = std::move(selected).value();
  }
  if (!to) {
    // settle() keeps a package that failed from running.
    return is_rollback_reason(code) && code != ResultCode::rolled_back_load
               ? record_failure(channel, code)
               : forget_rollback(channel.name());
  }
  return commit_rollback(turn, channel,
                         {.channel = channel.name(), .from = from, .to = *to, .code = code});
}

Expected<std::optional<PackageRef>> SwitchCoordinator::select_target(Turn& turn,
                                                                     DirectoryChannel& channel,
                                                                     const PackageRef& from,
                                                                     const PackageRef& recorded,
                                                                     ResultCode code) {
  std::optional target{recorded};
  while (target) {
    // Verified in this call, right before the link moves.
    const auto selected = select(turn, channel, *target);
    if (!selected) {
      return Unexpected{selected.error()};
    }
    if (selected.value()) {
      break;
    }
    auto other = choose(turn, channel, from, code);
    if (!other) {
      return other;
    }
    target = std::move(other).value();
    if (target) {
      const auto written =
          record_rollbacks({{channel.name(), from}}, {{channel.name(), target}}, code);
      if (!written) {
        return Unexpected{written.error()};
      }
    }
  }
  return target;
}

Expected<Done> SwitchCoordinator::forget_rollback(const std::string& channel) const {
  return done_or_error(dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        next.channels[channel].pending_rollback.reset();
        return next;
      }));
}

Expected<Done> SwitchCoordinator::commit_rollback(Turn& turn, DirectoryChannel& channel,
                                                  const ChannelMove& move) {
  const auto refused = record_of(channel.name())->start_refused;
  const auto now = dependencies_.clock.get().wall_now();
  const auto written = dependencies_.store.get().update(
      [&](const StateDocument& current) -> Expected<StateDocument> {
        auto next = current;
        if (!is_condemned(next.channels[channel.name()])) {
          auto logged = with_result(std::move(next), channel.name(), move.code, now);
          if (!logged) {
            return logged;
          }
          next = std::move(logged).value();
        }
        auto& entry = next.channels[channel.name()];
        const bool safe = matches(entry.safe, entry.safe_name, move.to);
        const auto artifact_id = artifact_id_of(entry, move.to);
        entry = with_new_current(std::move(entry), move.to, artifact_id,
                                 safe ? ChannelState::confirmed : ChannelState::trial);
        entry.failure_count = 0;
        return next;
      });
  if (!written) {
    return Unexpected{written.error()};
  }
  turn.report.moves.push_back(move);
  if (refused == ResultCode::rejected_manifest) {
    if (const auto removed = channel.remove(move.from); !removed) {
      turn.report.cleanup_error = removed.error();
    }
  }
  return Done{};
}

}  // namespace phm::runtime::channel
