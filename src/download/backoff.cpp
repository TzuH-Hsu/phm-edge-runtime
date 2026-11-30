// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <phm/runtime/download/backoff.hpp>

#include "download/schedule.hpp"

namespace phm::runtime::download {

MtRandomSource::MtRandomSource(std::uint64_t seed) : engine_{seed} {}

std::uint64_t MtRandomSource::uniform(std::uint64_t lo, std::uint64_t hi) {
  return std::uniform_int_distribution<std::uint64_t>{lo, hi}(engine_);
}

Backoff::Backoff(std::chrono::seconds initial, std::chrono::seconds max, RandomSource& random,
                 const Clock& clock)
    : initial_{detail::bounded_milliseconds(std::min(initial, max))},
      max_{detail::bounded_milliseconds(max)},
      interval_{initial_},
      random_{random},
      clock_{clock} {}

std::chrono::milliseconds Backoff::record_failure() {
  const auto upper = static_cast<std::uint64_t>(interval_.count());
  const auto ticks = random_.get().uniform(upper / 2, upper);
  const std::chrono::milliseconds wait{static_cast<std::chrono::milliseconds::rep>(ticks)};
  next_attempt_ = detail::steady_after(clock_.get().steady_now(), wait);
  interval_ += std::min(interval_, max_ - interval_);
  return wait;
}

void Backoff::record_success() noexcept {
  next_attempt_ = std::chrono::steady_clock::time_point::min();
  interval_ = initial_;
}

bool Backoff::may_attempt() const { return clock_.get().steady_now() >= next_attempt_; }

std::chrono::steady_clock::time_point Backoff::next_attempt() const noexcept {
  return next_attempt_;
}

std::chrono::milliseconds Backoff::current_interval() const noexcept { return interval_; }

}  // namespace phm::runtime::download
