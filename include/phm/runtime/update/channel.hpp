// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/package_ref.hpp"

namespace phm::runtime::update {

// Switches, restores and removes versions of an update channel.
// Keep the stateless interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class Channel {
 public:
  virtual ~Channel() = default;
  [[nodiscard]] virtual const std::string& name() const = 0;
  [[nodiscard]] virtual ChannelKind kind() const = 0;
  // Makes the staged, verified package the running one (atomic for directory channels).
  [[nodiscard]] virtual Expected<Done> switch_to(const PackageRef& staged) = 0;
  // Returns to a retained, previously verified package; downloads nothing.
  [[nodiscard]] virtual Expected<Done> roll_back_to(const PackageRef& safe) = 0;
  // Deletes a retained package that is not current.
  [[nodiscard]] virtual Expected<Done> remove(const PackageRef& package) = 0;
  // Directory: the package `current` points at; image: the booted slot's package.
  // Empty when nothing is installed.
  [[nodiscard]] virtual Expected<std::optional<PackageRef>> running_package() const = 0;
};

}  // namespace phm::runtime::update
