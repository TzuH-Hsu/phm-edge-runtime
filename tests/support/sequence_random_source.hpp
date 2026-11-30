// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "phm/runtime/download/backoff.hpp"

namespace phm::runtime::test {

enum class RandomPoint : std::uint8_t { low, high, midpoint };

class SequenceRandomSource final : public download::RandomSource {
 public:
  explicit SequenceRandomSource(std::initializer_list<RandomPoint> points) : points_(points) {}

  [[nodiscard]] std::uint64_t uniform(std::uint64_t low, std::uint64_t high) override {
    if (next_ == points_.size()) {
      return high;
    }
    switch (points_.at(next_++)) {
      case RandomPoint::low:
        return low;
      case RandomPoint::high:
        return high;
      case RandomPoint::midpoint:
        return low + ((high - low) / 2);
    }
    return high;
  }

 private:
  std::vector<RandomPoint> points_;
  std::size_t next_ = 0;
};

}  // namespace phm::runtime::test
