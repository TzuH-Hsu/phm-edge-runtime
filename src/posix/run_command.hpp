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

struct CommandResult {
  int exit_status = 0;
  CommandOutput output;
};

// As run_command, but every exit status is a result. A command that cannot be
// started or that a signal ends is external_command_failed.
[[nodiscard]] Expected<CommandResult> run_command_any_status(std::vector<std::string> argv);

// The first line of standard error, to explain a failure.
[[nodiscard]] std::string first_error_line(const CommandOutput& output);

// Runs argv (the first element is looked up in PATH) without a shell, with
// standard input from /dev/null, and waits for it. Anything but exit status 0
// is external_command_failed, with the arguments, the status and the first
// line of standard error in the message. There is no timeout.
[[nodiscard]] Expected<CommandOutput> run_command(std::vector<std::string> argv);

}  // namespace phm::runtime::posix
