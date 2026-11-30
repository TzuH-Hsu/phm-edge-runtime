// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/update/command_source.hpp"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <crt_externs.h>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "phm/runtime/update/source_json.hpp"

namespace phm::runtime::update {
namespace {

using SteadyClock = std::chrono::steady_clock;
using namespace std::chrono_literals;

Unexpected<Error> system_error(Errc code, std::string_view operation, int error) {
  return make_error(code, std::string(operation) + ": " + std::system_category().message(error));
}

class FileDescriptor {
 public:
  FileDescriptor() = default;
  explicit FileDescriptor(int fd) : fd_(fd) {}
  FileDescriptor(FileDescriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  FileDescriptor& operator=(FileDescriptor&& other) noexcept {
    if (this != &other) {
      close();
      fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
  }
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  ~FileDescriptor() { close(); }

  [[nodiscard]] int get() const { return fd_; }
  void close() {
    if (fd_ >= 0) {
      static_cast<void>(::close(std::exchange(fd_, -1)));
    }
  }

 private:
  int fd_ = -1;
};

struct Pipe {
  FileDescriptor read_end;
  FileDescriptor write_end;
};

int prepare_pipe_end(FileDescriptor& fd) {
  // The spawn actions always use separate descriptors from the standard streams,
  // including when the caller entered with one of those streams closed.
  if (fd.get() <= STDERR_FILENO) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX descriptor control.
    const int duplicate = ::fcntl(fd.get(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (duplicate < 0) {
      return errno;
    }
    fd = FileDescriptor(duplicate);
    return 0;
  }
#ifndef __linux__
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX descriptor control.
  if (::fcntl(fd.get(), F_SETFD, FD_CLOEXEC) < 0) {
    return errno;
  }
#endif
  return 0;
}

Expected<Pipe> make_pipe() {
  std::array<int, 2> descriptors{};
#ifdef __linux__
  const int result = ::pipe2(descriptors.data(), O_CLOEXEC);
#else
  const int result = ::pipe(descriptors.data());
#endif
  if (result < 0) {
    return system_error(Errc::io_failed, "pipe", errno);
  }

  Pipe pipe{.read_end = FileDescriptor(descriptors.front()),
            .write_end = FileDescriptor(descriptors.back())};
  for (auto* end : {&pipe.read_end, &pipe.write_end}) {
    if (const int error = prepare_pipe_end(*end); error != 0) {
      return system_error(Errc::io_failed, "fcntl pipe descriptor", error);
    }
  }
  return pipe;
}

int add_working_directory(posix_spawn_file_actions_t& actions) {
#if defined(__APPLE__) && __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ >= 260000
  return ::posix_spawn_file_actions_addchdir(&actions, "/");
#else
  return ::posix_spawn_file_actions_addchdir_np(&actions, "/");
#endif
}

class SpawnActions {
 public:
  SpawnActions() = default;
  SpawnActions(const SpawnActions&) = delete;
  SpawnActions& operator=(const SpawnActions&) = delete;
  SpawnActions(SpawnActions&&) = delete;
  SpawnActions& operator=(SpawnActions&&) = delete;
  ~SpawnActions() {
    if (error_ == 0) {
      static_cast<void>(::posix_spawn_file_actions_destroy(&actions_));
    }
  }

  [[nodiscard]] int error() const { return error_; }
  [[nodiscard]] const posix_spawn_file_actions_t* get() const { return &actions_; }

  int redirect(const Pipe& input, const Pipe& output) {
    int result = add_working_directory(actions_);
    if (result == 0) {
      result = ::posix_spawn_file_actions_adddup2(&actions_, input.read_end.get(), STDIN_FILENO);
    }
    if (result == 0) {
      result = ::posix_spawn_file_actions_adddup2(&actions_, output.write_end.get(), STDOUT_FILENO);
    }
    // The original descriptors all carry FD_CLOEXEC. Only the duplicated
    // standard streams survive exec.
    return result;
  }

 private:
  posix_spawn_file_actions_t actions_{};
  const int error_ = ::posix_spawn_file_actions_init(&actions_);
};

class SpawnAttributes {
 public:
  SpawnAttributes() = default;
  SpawnAttributes(const SpawnAttributes&) = delete;
  SpawnAttributes& operator=(const SpawnAttributes&) = delete;
  SpawnAttributes(SpawnAttributes&&) = delete;
  SpawnAttributes& operator=(SpawnAttributes&&) = delete;
  ~SpawnAttributes() {
    if (error_ == 0) {
      static_cast<void>(::posix_spawnattr_destroy(&attributes_));
    }
  }

  [[nodiscard]] int error() const { return error_; }
  [[nodiscard]] const posix_spawnattr_t* get() const { return &attributes_; }

  int set_process_group() {
    const int result = ::posix_spawnattr_setpgroup(&attributes_, 0);
    if (result != 0) {
      return result;
    }
    return ::posix_spawnattr_setflags(&attributes_, POSIX_SPAWN_SETPGROUP);
  }

 private:
  posix_spawnattr_t attributes_{};
  const int error_ = ::posix_spawnattr_init(&attributes_);
};

Expected<pid_t> start_child(std::vector<std::string>& argv, const Pipe& input, const Pipe& output) {
  SpawnActions actions;
  SpawnAttributes attributes;
  if (actions.error() != 0) {
    return system_error(Errc::external_command_failed, "posix_spawn file actions", actions.error());
  }
  if (attributes.error() != 0) {
    return system_error(Errc::external_command_failed, "posix_spawn attributes",
                        attributes.error());
  }
  if (const int error = actions.redirect(input, output); error != 0) {
    return system_error(Errc::external_command_failed, "posix_spawn redirect", error);
  }
  if (const int error = attributes.set_process_group(); error != 0) {
    return system_error(Errc::external_command_failed, "posix_spawn process group", error);
  }

  std::vector<char*> args;
  args.reserve(argv.size() + 1);
  for (auto& arg : argv) {
    args.push_back(arg.data());
  }
  args.push_back(nullptr);

#ifdef __APPLE__
  char* const* const environment = *::_NSGetEnviron();
#else
  char* const* const environment = ::environ;
#endif
  pid_t pid = 0;
  const int result =
      ::posix_spawn(&pid, args.front(), actions.get(), attributes.get(), args.data(), environment);
  if (result != 0) {
    return system_error(Errc::external_command_failed, "posix_spawn", result);
  }
  return pid;
}

class Child {
 public:
  explicit Child(pid_t pid) : pid_(pid) {}
  Child(const Child&) = delete;
  Child& operator=(const Child&) = delete;
  Child(Child&&) = delete;
  Child& operator=(Child&&) = delete;
  ~Child() {
    if (pid_ > 0) {
      static_cast<void>(::kill(-pid_, SIGKILL));
      reap();
    }
  }

  [[nodiscard]] Expected<std::optional<siginfo_t>> check_exit() {
    // Keep the leader waitable so failure cleanup can still signal its process group.
    siginfo_t status{};
    for (;;) {
      if (::waitid(P_PID, static_cast<id_t>(pid_), &status, WEXITED | WNOHANG | WNOWAIT) == 0) {
        return status.si_pid == 0 ? std::nullopt : std::optional{status};
      }
      const int error = errno;
      if (error == EINTR) {
        continue;
      }
      if (error == ECHILD) {
        pid_ = 0;
      }
      return system_error(Errc::io_failed, "waitid", error);
    }
  }

  void reap() {
    const auto pid = std::exchange(pid_, 0);
    int status = 0;
    while (::waitpid(pid, &status, 0) == -1 && errno == EINTR) {
    }
  }

 private:
  pid_t pid_;
};

// A process-wide signal disposition belongs to the caller. Block SIGPIPE on
// this thread just for the pipe write and consume only a newly pending signal.
class BlockSigpipe {
 public:
  BlockSigpipe() : error_(::pthread_sigmask(SIG_BLOCK, &signals_, &previous_)) {
    if (error_ == 0) {
      sigset_t pending{};
      ::sigpending(&pending);
      was_pending_ = sigismember(&pending, SIGPIPE) == 1;
    }
  }
  BlockSigpipe(const BlockSigpipe&) = delete;
  BlockSigpipe& operator=(const BlockSigpipe&) = delete;
  BlockSigpipe(BlockSigpipe&&) = delete;
  BlockSigpipe& operator=(BlockSigpipe&&) = delete;
  ~BlockSigpipe() {
    if (error_ == 0) {
      static_cast<void>(::pthread_sigmask(SIG_SETMASK, &previous_, nullptr));
    }
  }

  [[nodiscard]] int error() const { return error_; }

  void consume_generated_sigpipe() const {
    sigset_t pending{};
    if (!was_pending_ && ::sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1) {
      int received = 0;
      static_cast<void>(::sigwait(&signals_, &received));
    }
  }

 private:
  static sigset_t sigpipe_set() {
    sigset_t signals{};
    static_cast<void>(sigemptyset(&signals));
    static_cast<void>(sigaddset(&signals, SIGPIPE));
    return signals;
  }

  const sigset_t signals_ = sigpipe_set();
  sigset_t previous_{};
  const int error_;
  bool was_pending_ = false;
};

bool set_nonblocking(int fd) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX descriptor control.
  const int flags = ::fcntl(fd, F_GETFL);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX descriptor control.
  return flags != -1 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != -1;
}

Expected<Done> send_query(FileDescriptor& input, std::string_view& remaining) {
  const BlockSigpipe sigpipe;
  if (sigpipe.error() != 0) {
    return system_error(Errc::io_failed, "block SIGPIPE", sigpipe.error());
  }

  // Bound each transfer so there is always a chance to service stdout and the deadline.
  const auto size = std::min<std::size_t>(remaining.size(), 8192);
  const auto written = ::write(input.get(), remaining.data(), size);
  if (written < 0) {
    const int error = errno;
    if (error == EPIPE) {
      sigpipe.consume_generated_sigpipe();
      input.close();
    } else if (error != EAGAIN && error != EINTR) {
      return system_error(Errc::io_failed, "write source input", error);
    }
    return Done{};
  }

  remaining.remove_prefix(static_cast<std::size_t>(written));
  if (remaining.empty()) {
    input.close();
  }
  return Done{};
}

Expected<Done> read_answer(FileDescriptor& output, std::string& answer) {
  std::array<char, 8192> buffer{};
  const auto count = ::read(output.get(), buffer.data(), buffer.size());
  if (count < 0) {
    if (errno == EAGAIN || errno == EINTR) {
      return Done{};
    }
    return system_error(Errc::io_failed, "read source output", errno);
  }
  if (count == 0) {
    output.close();
    return Done{};
  }
  const auto size = static_cast<std::size_t>(count);
  if (size > kMaxAnswerBytes - answer.size()) {
    return make_error(Errc::external_command_failed, "source output exceeds the byte limit");
  }
  answer.append(buffer.data(), size);
  return Done{};
}

Unexpected<Error> exit_error(const siginfo_t& status) {
  const std::string detail = status.si_code == CLD_EXITED ? "status " : "signal ";
  return make_error(Errc::external_command_failed,
                    "source command exited with " + detail + std::to_string(status.si_status));
}

Expected<Done> poll_pipes(FileDescriptor& input, FileDescriptor& output, std::string_view& query,
                          std::string& answer, std::chrono::milliseconds wait) {
  std::array<pollfd, 2> events{{
      {.fd = input.get(), .events = POLLOUT, .revents = 0},
      {.fd = output.get(), .events = POLLIN, .revents = 0},
  }};
  constexpr std::chrono::milliseconds max_poll_wait{std::numeric_limits<int>::max()};
  const auto poll_wait = static_cast<int>(std::min(wait, max_poll_wait).count());
  if (::poll(events.data(), events.size(), poll_wait) < 0) {
    if (errno == EINTR) {
      return Done{};
    }
    return system_error(Errc::io_failed, "poll source pipes", errno);
  }
  if (events.front().revents != 0) {
    if (const auto sent = send_query(input, query); !sent) {
      return Unexpected<Error>{sent.error()};
    }
  }
  // Drain stdout even if stdin is back-pressured, so neither pipe can deadlock the other.
  if (events.back().revents != 0) {
    return read_answer(output, answer);
  }
  return Done{};
}

Expected<std::string> exchange(Child& child, FileDescriptor& input, FileDescriptor& output,
                               std::string_view query, std::chrono::seconds timeout) {
  const auto deadline = SteadyClock::now() + timeout;
  std::string answer;

  for (;;) {
    const auto remaining = deadline - SteadyClock::now();
    const auto observed = child.check_exit();
    if (!observed) {
      return Unexpected<Error>{observed.error()};
    }
    const auto& status = observed.value();
    if (status) {
      if (status->si_code != CLD_EXITED || status->si_status != 0) {
        return exit_error(*status);
      }
      if (input.get() < 0 && output.get() < 0) {
        child.reap();
        return answer;
      }
    }

    if (remaining <= SteadyClock::duration::zero()) {
      return make_error(Errc::external_command_failed,
                        "source command timed out after " + std::to_string(timeout.count()) + " s");
    }
    const auto until_deadline = std::chrono::ceil<std::chrono::milliseconds>(remaining);
    // A descendant can hold a pipe open after its leader exits.
    const auto wait = status ? until_deadline : std::min(until_deadline, 10ms);
    if (const auto pumped = poll_pipes(input, output, query, answer, wait); !pumped) {
      return Unexpected<Error>{pumped.error()};
    }
  }
}

}  // namespace

CommandSource::CommandSource(std::vector<std::string> argv, std::chrono::seconds timeout)
    : argv_(std::move(argv)), timeout_(timeout) {}

Expected<TargetAnswer> CommandSource::query_targets(const TargetQuery& query) {
  if (argv_.empty() || !argv_.front().starts_with('/') ||
      std::ranges::any_of(argv_,
                          [](const std::string& arg) {
                            return arg.empty() || arg.find('\0') != std::string::npos;
                          }) ||
      timeout_ < 1s || timeout_.count() > std::numeric_limits<int>::max()) {
    return make_error(Errc::invalid_argument, "invalid source command arguments or timeout");
  }
  const auto encoded = encode_target_query(query);

  auto input = make_pipe();
  if (!input) {
    return Unexpected<Error>{input.error()};
  }
  auto output = make_pipe();
  if (!output) {
    return Unexpected<Error>{output.error()};
  }
  if (!set_nonblocking(input.value().write_end.get()) ||
      !set_nonblocking(output.value().read_end.get())) {
    return system_error(Errc::io_failed, "set source pipe nonblocking", errno);
  }

  const auto pid = start_child(argv_, input.value(), output.value());
  if (!pid) {
    return Unexpected<Error>{pid.error()};
  }
  Child child(pid.value());
  input.value().read_end.close();
  output.value().write_end.close();
  const auto response =
      exchange(child, input.value().write_end, output.value().read_end, encoded, timeout_);
  if (!response) {
    return Unexpected<Error>{response.error()};
  }
  return decode_target_answer(response.value());
}

}  // namespace phm::runtime::update
