// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/package_ref.hpp"
#include "phm/runtime/result_code.hpp"
#include "phm/runtime/state/state_document.hpp"
#include "phm/runtime/version.hpp"

// What the switch coordinator reads from and writes to the state document.
namespace phm::runtime::channel {

// Records written before release names were kept have only a version.
[[nodiscard]] bool matches(const std::optional<Version>& version,
                           const std::optional<std::string>& name, const PackageRef& package);

// The retained package with this version and name. Without a name, a version that
// two packages share identifies neither.
[[nodiscard]] std::optional<PackageRef> find_retained(const std::vector<PackageRef>& retained,
                                                      const std::optional<Version>& version,
                                                      const std::optional<std::string>& name);

// The channel's package in the last combination in which every channel was safe.
[[nodiscard]] std::optional<PackageRef> last_all_safe(const state::StateDocument& document,
                                                      std::string_view channel,
                                                      const std::vector<PackageRef>& retained);

// Empty for a shipped package, and when the record does not tell.
[[nodiscard]] std::string artifact_id_of(const state::ChannelRecord& record,
                                         const PackageRef& package);

// True when this very artifact failed on this device.
[[nodiscard]] bool has_failed(const state::StateDocument& document, std::string_view channel,
                              const PackageRef& package);

enum class Block : std::uint8_t {
  none,
  frozen,  // the source withdrew it; it did not fail on this device
  failed,
};
// With a known artifact ID exactly that artifact, else any with this version.
[[nodiscard]] Block block_of(const state::StateDocument& document, std::string_view channel,
                             const PackageRef& package);

// rolled_back_health, rolled_back_boot, rolled_back_manual or rolled_back_load.
[[nodiscard]] bool is_rollback_reason(ResultCode code);
// The current package failed or was rejected, and its result is recorded.
[[nodiscard]] bool is_condemned(const state::ChannelRecord& record);
[[nodiscard]] bool is_safe(const state::ChannelRecord& record);

// The link decides what is current: a switch may have ended after the rename.
[[nodiscard]] state::ChannelRecord with_running(state::ChannelRecord record,
                                                const PackageRef& running);
[[nodiscard]] state::ChannelRecord with_new_current(state::ChannelRecord record,
                                                    const PackageRef& package,
                                                    const std::string& artifact_id,
                                                    state::ChannelState state);
[[nodiscard]] state::ChannelRecord without_target(state::ChannelRecord record);
// Drops every reference to a deleted package.
[[nodiscard]] state::StateDocument without_package(state::StateDocument document,
                                                   std::string_view channel,
                                                   const PackageRef& package);
// Appends a result for the channel's current package, and blocks the package
// when the code and its artifact ID allow it.
[[nodiscard]] Expected<state::StateDocument> with_result(state::StateDocument document,
                                                         const std::string& channel,
                                                         ResultCode code, WallTime at);
// Records the combination when every channel is safe.
[[nodiscard]] state::StateDocument with_all_safe(state::StateDocument document);

}  // namespace phm::runtime::channel
