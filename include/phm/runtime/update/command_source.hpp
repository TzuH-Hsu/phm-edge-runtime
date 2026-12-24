// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

#include "phm/runtime/update/source.hpp"

namespace phm::runtime::update {

inline constexpr std::size_t kMaxAnswerBytes = 1'048'576;

// Runs update.source_command without a shell, writes the query JSON to its
// standard input, reads the answer JSON from its standard output.
class CommandSource final : public Source {
 public:
  // argv: update.source_command (argv[0] is an absolute path).
  // timeout: update.source_timeout_s.
  CommandSource(std::vector<std::string> argv, std::chrono::seconds timeout);

  [[nodiscard]] Expected<TargetAnswer> query_targets(const TargetQuery& query) override;

 private:
  std::vector<std::string> argv_;
  std::chrono::seconds timeout_;
};

}  // namespace phm::runtime::update
