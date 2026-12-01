// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "phm/runtime/error.hpp"
#include "phm/runtime/state/result_record.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::update {

struct ChannelTarget {
  std::string channel;
  std::string artifact_id;  // server's identifier, opaque
  std::string name;         // artifact name
  Version version;
  std::optional<std::string> manifest_url;   // directory channels
  std::optional<std::string> signature_url;  // directory channels
  std::optional<std::string> bundle_url;     // image channel

  friend bool operator==(const ChannelTarget&, const ChannelTarget&) = default;
};

struct FrozenVersion {
  std::string channel;
  std::string artifact_id;
  Version version;

  friend bool operator==(const FrozenVersion&, const FrozenVersion&) = default;
};

struct TargetQuery {
  std::vector<state::ResultRecord> unacknowledged_results;
};

struct TargetAnswer {
  std::vector<ChannelTarget> targets;  // at most one per channel
  std::vector<FrozenVersion> frozen;
  std::vector<FrozenVersion> timed_out_images;  // channel, artifact ID and version
  std::optional<std::uint64_t> acknowledged_result_id;

  friend bool operator==(const TargetAnswer&, const TargetAnswer&) = default;
};

// Supplied by the application. The library defines no server protocol.
// Keep the stateless interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class Source {
 public:
  virtual ~Source() = default;
  // Return Errc::edge_not_active when the source denies the device identity.
  [[nodiscard]] virtual Expected<TargetAnswer> query_targets(const TargetQuery& query) = 0;
};

}  // namespace phm::runtime::update
