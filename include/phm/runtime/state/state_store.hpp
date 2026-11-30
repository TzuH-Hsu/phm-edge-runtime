// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/clock.hpp"
#include "phm/runtime/config/settings.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/state/state_document.hpp"

namespace phm::runtime::state {

// The system calls of one durable write, separated so a test can stop after any step.
// Preserve the interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class FileOps {
 public:
  virtual ~FileOps() = default;
  // Empty optional: the file does not exist.
  [[nodiscard]] virtual Expected<std::optional<std::string>> read_file(
      const std::filesystem::path& path) = 0;
  // open(O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644) and write all bytes.
  [[nodiscard]] virtual Expected<Done> write_file(const std::filesystem::path& path,
                                                  std::string_view content) = 0;
  [[nodiscard]] virtual Expected<Done> fsync_file(const std::filesystem::path& path) = 0;
  [[nodiscard]] virtual Expected<Done> rename_file(const std::filesystem::path& from,
                                                   const std::filesystem::path& to) = 0;
  [[nodiscard]] virtual Expected<Done> fsync_directory(const std::filesystem::path& dir) = 0;
  [[nodiscard]] virtual Expected<Done> remove_if_exists(const std::filesystem::path& path) = 0;
};

[[nodiscard]] std::unique_ptr<FileOps> make_posix_file_ops();

struct StateStoreOptions {
  std::filesystem::path state_file;               // update.state_file
  std::filesystem::path shipped_versions_file;    // update.shipped_versions_file
  std::vector<config::ChannelSettings> channels;  // update.channels
  std::chrono::milliseconds lock_timeout{10000};
};

// Exclusive flock on "<state_file>.lock" (created 0600 when missing).
// Shared by the supervisor and the rescue command.
class StateFileLock {
 public:
  // Retries every 50 ms; after timeout: busy. Other failures: io_failed.
  [[nodiscard]] static Expected<StateFileLock> acquire(const std::filesystem::path& state_file,
                                                       std::chrono::milliseconds timeout);
  StateFileLock(StateFileLock&& other) noexcept;
  StateFileLock& operator=(StateFileLock&& other) noexcept;
  StateFileLock(const StateFileLock&) = delete;
  StateFileLock& operator=(const StateFileLock&) = delete;
  ~StateFileLock();  // releases the lock and closes the descriptor

 private:
  explicit StateFileLock(int fd) noexcept;
  int fd_ = -1;
};

// The persistent state of every channel. One object per process.
class StateStore {
 public:
  using Change = std::function<Expected<StateDocument>(const StateDocument&)>;

  // Holds the StateFileLock while removing a leftover "<state_file>.tmp",
  // reading the state file, and writing any channel records initialised from
  // the shipped versions. A lock timeout leaves the temporary file untouched.
  [[nodiscard]] static Expected<std::unique_ptr<StateStore>> open(
      StateStoreOptions options, const Clock& clock,
      std::unique_ptr<FileOps> file_ops = make_posix_file_ops());

  StateStore(const StateStore&) = delete;
  StateStore& operator=(const StateStore&) = delete;
  StateStore(StateStore&&) = delete;
  StateStore& operator=(StateStore&&) = delete;
  ~StateStore();

  // The document as last read or written by this object.
  [[nodiscard]] const StateDocument& document() const noexcept;

  // Takes the StateFileLock, re-reads the file when another process changed it, applies
  // change, and writes the result durably with revision + 1. A change that
  // returns its input unchanged writes nothing. Successful calls ensure the
  // committed state is durable and return the document now on disk.
  // Stamp any new image switch or trial-entry revision in the callback using
  // its input revision + 1. A changed document at the maximum revision fails
  // before writing; it cannot commit a wrapped phase revision.
  [[nodiscard]] Expected<StateDocument> update(const Change& change);

  // Pass an empty candidate for a new change. If rename succeeds but directory
  // sync fails, the exact visible document is returned in visible_candidate.
  // Pass it back to retry the sync under the lock without invoking change. The
  // candidate is cleared when durable, or with busy if superseded.
  [[nodiscard]] Expected<StateDocument> update(const Change& change,
                                               std::optional<StateDocument>& visible_candidate);

 private:
  struct Impl;
  explicit StateStore(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace phm::runtime::state
