// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <chrono>

namespace phm::runtime::download::detail {

// The portable steady clock may have fewer representable seconds than the
// caller's duration type. Limit before converting to its native tick size.
inline std::chrono::milliseconds bounded_milliseconds(std::chrono::seconds duration) {
  using namespace std::chrono;
  const auto limit = duration_cast<seconds>(steady_clock::duration::max());
  return duration_cast<milliseconds>(std::clamp(duration, seconds::zero(), limit));
}

inline std::chrono::steady_clock::time_point steady_after(std::chrono::steady_clock::time_point now,
                                                          std::chrono::milliseconds wait) {
  using namespace std::chrono;
  const auto ticks = duration_cast<steady_clock::duration>(wait);
  const auto latest_start = steady_clock::time_point::max() - ticks;
  return std::min(now, latest_start) + ticks;
}

}  // namespace phm::runtime::download::detail
