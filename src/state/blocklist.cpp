// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/state/blocklist.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace phm::runtime::state {
namespace {

StateDocument with_entry(StateDocument document, BlocklistEntry entry) {
  if (!Blocklist::contains(document, entry.channel, entry.artifact_id, entry.version)) {
    document.blocklist.push_back(std::move(entry));
  }
  return document;
}

}  // namespace

bool Blocklist::blocks(ResultCode code) {
  switch (code) {
    case ResultCode::rolled_back_health:
    case ResultCode::rolled_back_boot:
    case ResultCode::rolled_back_manual:
    case ResultCode::rolled_back_load:
    case ResultCode::rejected_signature:
    case ResultCode::rejected_channel:
    case ResultCode::rejected_manifest:
    case ResultCode::rejected_hash:
      return true;
    case ResultCode::applied:
    case ResultCode::confirmed:
    case ResultCode::rejected_downgrade:
    case ResultCode::rejected_blacklisted:
    case ResultCode::rejected_upgrade_path:
    case ResultCode::rejected_incompatible:
    case ResultCode::rejected_unavailable:
    case ResultCode::rolled_back_dependency:
    case ResultCode::rolled_back:
      return false;
  }
  return false;
}

bool Blocklist::contains(const StateDocument& document, std::string_view channel,
                         std::string_view artifact_id, const Version& version) {
  return std::ranges::any_of(document.blocklist, [&](const BlocklistEntry& entry) {
    return entry.channel == channel && entry.artifact_id == artifact_id && entry.version == version;
  });
}

StateDocument Blocklist::add_for_result(StateDocument document, std::string_view channel,
                                        std::string_view artifact_id, const Version& version,
                                        ResultCode code, WallTime at) {
  if (!blocks(code)) {
    return document;
  }
  return with_entry(std::move(document), {.channel = std::string{channel},
                                          .artifact_id = std::string{artifact_id},
                                          .version = version,
                                          .code = std::string{to_string(code)},
                                          .at = at});
}

StateDocument Blocklist::add_frozen(StateDocument document,
                                    std::span<const update::FrozenVersion> frozen, WallTime at) {
  for (const auto& version : frozen) {
    document = with_entry(std::move(document), {.channel = version.channel,
                                                .artifact_id = version.artifact_id,
                                                .version = version.version,
                                                .code = "frozen",
                                                .at = at});
  }
  return document;
}

}  // namespace phm::runtime::state
