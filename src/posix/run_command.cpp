// SPDX-License-Identifier: Apache-2.0
#include "posix/run_command.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <crt_externs.h>
#endif

#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <string_view>
#include <system_error>
#include <utility>

#include "posix/file_descriptor.hpp"

namespace phm::runtime::posix {
namespace {

Unexpected<Error> io_error(std::string_view operation, int error) {
  return make_error(Errc::io_failed,
                    std::string{operation} + ": " + std::system_category().message(error));
}

// A file without a name takes any amount of output without a reader, so neither
// the command nor a process it leaves behind can block this one.
Expected<FileDescriptor> make_output_file() {
#ifdef __linux__
  // In memory: a service must also restart when the disk is full or read-only.
  FileDescriptor file{::memfd_create("command-output", MFD_CLOEXEC)};
#else
  std::string path = "/tmp/command-output-XXXXXX";
  FileDescriptor file{::mkostemp(path.data(), O_CLOEXEC)};
  static_cast<void>(::unlink(path.c_str()));
#endif
  if (file.get() == -1) {
    return io_error("create output file", errno);
  }
  return file;
}

Expected<std::string> read_all(const FileDescriptor& file) {
  std::string content;
  std::array<char, 4096> buffer{};
  for (;;) {
    const auto count = retry_interrupted([&] {
      return ::pread(file.get(), buffer.data(), buffer.size(), static_cast<off_t>(content.size()));
    });
    if (count == -1) {
      return io_error("read command output", errno);
    }
    if (count == 0) {
      return content;
    }
    content.append(buffer.data(), static_cast<std::size_t>(count));
  }
}

class SpawnActions {
 public:
  SpawnActions() = default;
  SpawnActions(const SpawnActions&) = delete;
  SpawnActions& operator=(const SpawnActions&) = delete;
  SpawnActions(SpawnActions&&) = delete;
  SpawnActions& operator=(SpawnActions&&) = delete;
  ~SpawnActions() {
    if (init_error_ == 0) {
      static_cast<void>(::posix_spawn_file_actions_destroy(&actions_));
    }
  }

  int redirect(int standard_output, int standard_error) {
    if (init_error_ != 0) {
      return init_error_;
    }
    int error = ::posix_spawn_file_actions_adddup2(&actions_, standard_output, STDOUT_FILENO);
    if (error == 0) {
      error = ::posix_spawn_file_actions_adddup2(&actions_, standard_error, STDERR_FILENO);
    }
    if (error == 0) {
      error = ::posix_spawn_file_actions_addopen(&actions_, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    }
    return error;
  }
  [[nodiscard]] const posix_spawn_file_actions_t* get() const { return &actions_; }

 private:
  posix_spawn_file_actions_t actions_{};
  int init_error_ = ::posix_spawn_file_actions_init(&actions_);
};

class SpawnAttributes {
 public:
  SpawnAttributes() = default;
  SpawnAttributes(const SpawnAttributes&) = delete;
  SpawnAttributes& operator=(const SpawnAttributes&) = delete;
  SpawnAttributes(SpawnAttributes&&) = delete;
  SpawnAttributes& operator=(SpawnAttributes&&) = delete;
  ~SpawnAttributes() {
    if (init_error_ == 0) {
      static_cast<void>(::posix_spawnattr_destroy(&attributes_));
    }
  }

  // The command must end on signals that this process blocks to wait for them.
  int unblock_signals() {
    if (init_error_ != 0) {
      return init_error_;
    }
    sigset_t none{};
    static_cast<void>(sigemptyset(&none));
    const int error = ::posix_spawnattr_setsigmask(&attributes_, &none);
    return error != 0 ? error : ::posix_spawnattr_setflags(&attributes_, POSIX_SPAWN_SETSIGMASK);
  }
  [[nodiscard]] const posix_spawnattr_t* get() const { return &attributes_; }

 private:
  posix_spawnattr_t attributes_{};
  int init_error_ = ::posix_spawnattr_init(&attributes_);
};

int spawn(std::vector<std::string>& argv, const SpawnActions& actions, pid_t& pid) {
  SpawnAttributes attributes;
  if (const int error = attributes.unblock_signals(); error != 0) {
    return error;
  }
  std::vector<char*> arguments;
  arguments.reserve(argv.size() + 1);
  for (auto& argument : argv) {
    arguments.push_back(argument.data());
  }
  arguments.push_back(nullptr);
#ifdef __APPLE__
  char* const* const environment = *::_NSGetEnviron();
#else
  char* const* const environment = ::environ;
#endif
  return ::posix_spawnp(&pid, arguments.front(), actions.get(), attributes.get(), arguments.data(),
                        environment);
}

std::string joined(const std::vector<std::string>& argv) {
  std::string text;
  for (const auto& argument : argv) {
    text += (text.empty() ? "" : " ") + argument;
  }
  return text;
}

}  // namespace

std::string first_error_line(const CommandOutput& output) {
  return output.standard_error.substr(0, output.standard_error.find('\n'));
}

Expected<CommandOutput> run_command(std::vector<std::string> argv) {
  const auto command = joined(argv);
  auto result = run_command_any_status(std::move(argv));
  if (!result) {
    return Unexpected{result.error()};
  }
  auto finished = std::move(result).value();
  if (finished.exit_status != 0) {
    return make_error(Errc::external_command_failed, command + ": exit status " +
                                                         std::to_string(finished.exit_status) +
                                                         ": " + first_error_line(finished.output));
  }
  return std::move(finished.output);
}

Expected<CommandResult> run_command_any_status(std::vector<std::string> argv) {
  if (argv.empty()) {
    return make_error(Errc::invalid_argument, "empty command");
  }
  const auto output = make_output_file();
  if (!output) {
    return Unexpected{output.error()};
  }
  const auto errors = make_output_file();
  if (!errors) {
    return Unexpected{errors.error()};
  }

  SpawnActions actions;
  int error = actions.redirect(output.value().get(), errors.value().get());
  pid_t pid = 0;
  if (error == 0) {
    error = spawn(argv, actions, pid);
  }
  if (error != 0) {
    return make_error(Errc::external_command_failed,
                      joined(argv) + ": " + std::system_category().message(error));
  }
  int status = 0;
  if (retry_interrupted([&] { return ::waitpid(pid, &status, 0); }) == -1) {
    return io_error("wait for " + joined(argv), errno);
  }

  auto standard_output = read_all(output.value());
  auto standard_error = read_all(errors.value());
  if (!standard_output || !standard_error) {
    return Unexpected{!standard_output ? standard_output.error() : standard_error.error()};
  }
  CommandOutput texts{.standard_output = std::move(standard_output).value(),
                      .standard_error = std::move(standard_error).value()};
  if (!WIFEXITED(status)) {
    return make_error(Errc::external_command_failed, joined(argv) + ": signal " +
                                                         std::to_string(WTERMSIG(status)) + ": " +
                                                         first_error_line(texts));
  }
  return CommandResult{.exit_status = WEXITSTATUS(status), .output = std::move(texts)};
}

}  // namespace phm::runtime::posix
