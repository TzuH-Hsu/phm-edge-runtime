// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <mutex>

#include "phm/runtime/clock.hpp"

namespace phm::runtime::test {

class FakeClock final : public Clock {
 public:
  explicit FakeClock(WallTime initial = {}) : wall_{initial} {}

  [[nodiscard]] WallTime wall_now() const override {
    const std::scoped_lock lock{mutex_};
    return wall_;
  }

  [[nodiscard]] std::chrono::steady_clock::time_point steady_now() const override {
    const std::scoped_lock lock{mutex_};
    return steady_;
  }

  void advance(std::chrono::milliseconds interval) {
    const std::scoped_lock lock{mutex_};
    wall_ += interval;
    steady_ += interval;
  }

 private:
  mutable std::mutex mutex_;
  WallTime wall_;
  std::chrono::steady_clock::time_point steady_{};
};

}  // namespace phm::runtime::test
