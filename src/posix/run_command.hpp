// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include "phm/runtime/error.hpp"

namespace phm::runtime::posix {

struct CommandOutput {
  std::string standard_output;
  std::string standard_error;
};

// Runs argv (the first element is looked up in PATH) without a shell, with
// standard input from /dev/null, and waits for it. Anything but exit status 0
// is external_command_failed, with the arguments, the status and the first
// line of standard error in the message. There is no timeout.
[[nodiscard]] Expected<CommandOutput> run_command(std::vector<std::string> argv);

}  // namespace phm::runtime::posix
