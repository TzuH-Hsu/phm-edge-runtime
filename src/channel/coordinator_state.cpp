// SPDX-License-Identifier: Apache-2.0
#include "channel/coordinator_state.hpp"

#include <algorithm>
#include <ranges>
#include <utility>

#include "phm/runtime/state/blocklist.hpp"
#include "phm/runtime/state/result_log.hpp"

namespace phm::runtime::channel {

using state::ChannelRecord;
using state::ChannelState;
using state::StateDocument;

bool matches(const std::optional<Version>& version, const std::optional<std::string>& name,
             const PackageRef& package) {
  return version == package.version && (!name || *name == package.name);
}

std::optional<PackageRef> find_retained(const std::vector<PackageRef>& retained,
                                        const std::optional<Version>& version,
                                        const std::optional<std::string>& name) {
  const auto is_match = [&](const PackageRef& package) { return matches(version, name, package); };
  const auto found = std::ranges::find_if(retained, is_match);
  if (found == retained.end() || std::ranges::count_if(retained, is_match) != 1) {
    return std::nullopt;
  }
  return *found;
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

std::string artifact_id_of(const ChannelRecord& record, const PackageRef& package) {
  if (record.current_artifact_id && matches(record.current, record.current_name, package)) {
    return *record.current_artifact_id;
  }
  if (record.safe_artifact_id && matches(record.safe, record.safe_name, package)) {
    return *record.safe_artifact_id;
  }
  if (record.target_artifact_id && matches(record.target, record.target_name, package)) {
    return *record.target_artifact_id;
  }
  const auto known = record.package_artifact_ids.find(package.directory_name());
  return known == record.package_artifact_ids.end() ? std::string{} : known->second;
}

Block block_of(const StateDocument& document, std::string_view channel, const PackageRef& package) {
  const auto record = document.channels.find(channel);
  const auto artifact_id =
      record == document.channels.end() ? std::string{} : artifact_id_of(record->second, package);
  auto block = Block::none;
  for (const auto& entry : document.blocklist) {
    if (entry.channel == channel && entry.version == package.version &&
        (artifact_id.empty() || entry.artifact_id == artifact_id)) {
      block = std::max(block, entry.code == "frozen" ? Block::frozen : Block::failed);
    }
  }
  return block;
}

bool has_failed(const StateDocument& document, std::string_view channel,
                const PackageRef& package) {
  const auto record = document.channels.find(channel);
  return record != document.channels.end() && !artifact_id_of(record->second, package).empty() &&
         block_of(document, channel, package) == Block::failed;
}

bool is_rollback_reason(ResultCode code) {
  return code == ResultCode::rolled_back_health || code == ResultCode::rolled_back_boot ||
         code == ResultCode::rolled_back_manual || code == ResultCode::rolled_back_load;
}

bool is_condemned(const ChannelRecord& record) {
  return record.start_refused && record.start_refused != ResultCode::rejected_incompatible;
}

bool is_safe(const ChannelRecord& record) {
  return record.current == record.safe &&
         (!record.current_name || !record.safe_name || record.current_name == record.safe_name);
}

ChannelRecord without_target(ChannelRecord record) {
  record.target.reset();
  record.target_name.reset();
  record.target_artifact_id.reset();
  return record;
}

ChannelRecord with_running(ChannelRecord record, const PackageRef& running) {
  auto artifact_id = artifact_id_of(record, running);
  record.current = running.version;
  record.current_name = running.name;
  record.current_artifact_id =
      artifact_id.empty() ? std::nullopt : std::optional{std::move(artifact_id)};
  return record;
}

ChannelRecord with_new_current(ChannelRecord record, const PackageRef& package,
                               const std::string& artifact_id, ChannelState state) {
  if (record.current && record.current_name && record.current_artifact_id) {
    // The outgoing package stays installed for a while.
    const PackageRef outgoing{.name = *record.current_name, .version = *record.current};
    record.package_artifact_ids.insert_or_assign(outgoing.directory_name(),
                                                 *record.current_artifact_id);
  }
  record = without_target(std::move(record));
  record.state = state;
  record.current = package.version;
  record.current_name = package.name;
  record.current_artifact_id = artifact_id.empty() ? std::nullopt : std::optional{artifact_id};
  if (!artifact_id.empty()) {
    record.package_artifact_ids.insert_or_assign(package.directory_name(), artifact_id);
  }
  record.trial_started_at.reset();
  record.applied_at.reset();
  record.boot_health_passed = false;
  record.pending_rollback.reset();
  record.restart_pending = true;
  record.start_refused.reset();
  return record;
}

StateDocument without_package(StateDocument document, std::string_view channel,
                              const PackageRef& package) {
  const auto safe = document.last_all_safe.find(channel);
  const auto safe_name = document.last_all_safe_names.find(channel);
  const bool named = safe_name != document.last_all_safe_names.end();
  if (safe != document.last_all_safe.end() &&
      matches(safe->second, named ? std::optional{safe_name->second} : std::nullopt, package)) {
    document.last_all_safe.erase(safe);
    if (named) {
      document.last_all_safe_names.erase(safe_name);
    }
  }
  const auto found = document.channels.find(channel);
  if (found == document.channels.end()) {
    return document;
  }
  auto& record = found->second;
  if (matches(record.safe, record.safe_name, package)) {
    record.safe.reset();
    record.safe_name.reset();
    record.safe_artifact_id.reset();
  }
  if (matches(record.target, record.target_name, package)) {
    record = without_target(std::move(record));
    record.state = is_safe(record) ? ChannelState::confirmed : ChannelState::trial;
  }
  return document;
}

Expected<StateDocument> with_result(StateDocument document, const std::string& channel,
                                    ResultCode code, WallTime at) {
  const auto found = document.channels.find(channel);
  const auto current = found == document.channels.end() ? std::nullopt : found->second.current;
  if (!current) {
    return document;
  }
  const auto version = *current;
  const auto artifact_id = found->second.current_artifact_id.value_or("");
  if (!artifact_id.empty()) {
    document = state::Blocklist::add_for_result(std::move(document), channel, artifact_id, version,
                                                code, at);
  }
  return state::ResultLog::append(
      std::move(document),
      {.channel = channel, .artifact_id = artifact_id, .version = version, .code = code}, at);
}

StateDocument with_all_safe(StateDocument document) {
  if (!std::ranges::all_of(document.channels | std::views::values, [](const auto& record) {
        return is_safe(record) && !record.start_refused && !record.pending_rollback;
      })) {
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

}  // namespace phm::runtime::channel
