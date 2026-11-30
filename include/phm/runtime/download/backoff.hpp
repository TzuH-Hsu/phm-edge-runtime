// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <random>

#include "phm/runtime/clock.hpp"

namespace phm::runtime::download {

// Preserve the stateless interface copy operations for derived classes.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class RandomSource {
 public:
  virtual ~RandomSource() = default;
  // A uniformly distributed value in [lo, hi], both inclusive; lo <= hi.
  [[nodiscard]] virtual std::uint64_t uniform(std::uint64_t lo, std::uint64_t hi) = 0;
};

// std::mt19937_64 with std::uniform_int_distribution. The supervisor seeds it from
// std::random_device; tests pass a fixed seed.
class MtRandomSource final : public RandomSource {
 public:
  explicit MtRandomSource(std::uint64_t seed);
  [[nodiscard]] std::uint64_t uniform(std::uint64_t lo, std::uint64_t hi) override;

 private:
  std::mt19937_64 engine_;
};

// One object, shared by query and download failures.
class Backoff {
 public:
  // initial = update.retry_initial_s, max = update.retry_max_backoff_s, both > 0.
  // When max < initial, every interval is max.
  Backoff(std::chrono::seconds initial, std::chrono::seconds max, RandomSource& random,
          const Clock& clock);

  // wait = uniform(interval / 2, interval) in milliseconds; next attempt = steady_now() + wait;
  // then interval = min(2 * interval, max). Returns the wait.
  std::chrono::milliseconds record_failure();
  // Clears a pending wait and resets the interval to initial.
  void record_success() noexcept;
  // True when no wait is pending or it has elapsed (steady clock).
  [[nodiscard]] bool may_attempt() const;
  [[nodiscard]] std::chrono::steady_clock::time_point next_attempt() const noexcept;
  [[nodiscard]] std::chrono::milliseconds current_interval() const noexcept;

 private:
  std::chrono::milliseconds initial_;
  std::chrono::milliseconds max_;
  std::chrono::milliseconds interval_;
  std::chrono::steady_clock::time_point next_attempt_ =
      std::chrono::steady_clock::time_point::min();
  std::reference_wrapper<RandomSource> random_;
  std::reference_wrapper<const Clock> clock_;
};

}  // namespace phm::runtime::download
