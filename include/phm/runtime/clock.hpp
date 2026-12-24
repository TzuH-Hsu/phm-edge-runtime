// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace phm::runtime {

using WallTime = std::chrono::sys_time<std::chrono::milliseconds>;  // UTC, ms

// Keep the stateless interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class Clock {
 public:
  virtual ~Clock() = default;
  [[nodiscard]] virtual WallTime wall_now() const = 0;
  [[nodiscard]] virtual std::chrono::steady_clock::time_point steady_now() const = 0;
};

// std::chrono::system_clock truncated to milliseconds, and std::chrono::steady_clock.
class SystemClock final : public Clock {
 public:
  [[nodiscard]] WallTime wall_now() const override;
  [[nodiscard]] std::chrono::steady_clock::time_point steady_now() const override;
};

// "2026-01-01T00:00:00.000Z": UTC, three fraction digits. Empty outside years 0000–9999.
[[nodiscard]] std::string format_wall_time(WallTime time);
// Accepts only the shape above; anything else (offsets, other precision) is empty.
[[nodiscard]] std::optional<WallTime> parse_wall_time(std::string_view text);

}  // namespace phm::runtime
