// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::update {

// Switches, restores and removes versions of an update channel.
// Keep the stateless interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class Channel {
 public:
  virtual ~Channel() = default;
  [[nodiscard]] virtual const std::string& name() const = 0;
  [[nodiscard]] virtual ChannelKind kind() const = 0;
  // Makes the staged, verified version the running one (atomic for directory channels).
  [[nodiscard]] virtual Expected<Done> switch_to(const Version& staged) = 0;
  // Returns to a retained, previously verified version; downloads nothing.
  [[nodiscard]] virtual Expected<Done> roll_back_to(const Version& safe) = 0;
  // Deletes a retained version that is not current.
  [[nodiscard]] virtual Expected<Done> remove(const Version& version) = 0;
  // Directory: the version `current` points at; image: the booted slot's version.
  // Empty when nothing is installed.
  [[nodiscard]] virtual Expected<std::optional<Version>> running_version() const = 0;
};

}  // namespace phm::runtime::update
