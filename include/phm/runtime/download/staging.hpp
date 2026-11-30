// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "phm/runtime/error.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::download {

struct StagedVersion {
  std::string channel;
  Version version;
  std::string artifact_id;

  friend bool operator==(const StagedVersion&, const StagedVersion&) = default;
};

namespace detail {

class StagingFd {
 public:
  explicit StagingFd(int fd = -1) noexcept;
  StagingFd(StagingFd&& other) noexcept;
  StagingFd& operator=(StagingFd&& other) noexcept;
  StagingFd(const StagingFd&) = delete;
  StagingFd& operator=(const StagingFd&) = delete;
  ~StagingFd();

  [[nodiscard]] int get() const noexcept;
  [[nodiscard]] int release() noexcept;

 private:
  int fd_;
};

}  // namespace detail

class ReadFile {
 public:
  [[nodiscard]] int fd() const noexcept;
  [[nodiscard]] std::uint64_t size() const noexcept;

 private:
  friend class StagingArea;
  ReadFile(detail::StagingFd file, std::uint64_t size);

  detail::StagingFd file_;
  std::uint64_t size_;
};

// Holds an exclusive staging transaction. Destroy it to release the lock.
class StagingLock {
 private:
  friend class StagingArea;
  explicit StagingLock(detail::StagingFd directory);

  detail::StagingFd directory_;
};

// An open "<name>.part" file. The read-only descriptor refers to the same inode as the writer.
class PartFile {
 public:
  [[nodiscard]] int fd() const noexcept;
  [[nodiscard]] std::uint64_t size() const noexcept;
  [[nodiscard]] Expected<Done> truncate_to_zero();
  [[nodiscard]] Expected<Done> truncate_to(std::uint64_t length);
  [[nodiscard]] Expected<Done> append(std::span<const std::byte> bytes);
  // Checkpoint the file and directory before recording its durable length.
  [[nodiscard]] Expected<Done> sync() const;
  // Sync, rename the verified inode to the final name, and sync the directory.
  [[nodiscard]] Expected<Done> complete() &&;

 private:
  friend class StagingArea;
  PartFile(detail::StagingFd directory, detail::StagingFd writer, detail::StagingFd reader,
           std::string name, std::uint64_t size);

  detail::StagingFd directory_;
  detail::StagingFd writer_;
  detail::StagingFd reader_;
  std::string name_;
  std::uint64_t size_;
};

// Layout: <staging_dir>/<channel>/<version>/{manifest.json,manifest.json.sig,files/<path>}
// or bundle.raucb. Partial files have the suffix ".part". The directory switch assembles the
// verified manifest pair and payloads together, then atomically replaces the current link.
// Keep a lock for the whole transaction, including verification and publication.
class StagingArea {
 public:
  // staging_dir must be a dedicated existing directory with no symbolic links in its path.
  // Each directory channel root must share its filesystem and be outside its cleanup scope.
  [[nodiscard]] static Expected<StagingArea> open(
      const std::filesystem::path& staging_dir,
      std::span<const std::filesystem::path> directory_channel_roots);

  // Returns busy if another staging transaction holds the lock.
  [[nodiscard]] Expected<StagingLock> lock() const;
  // Purge an unowned or mismatched version directory, then durably record the supplied
  // identity before creating payloads. Requires the staging transaction lock.
  [[nodiscard]] Expected<Done> bind(const StagedVersion& version);

  // relative_name is manifest.json, manifest.json.sig, bundle.raucb or files/<path>.
  // These operations require a bound identity. A missing final name yields an empty optional.
  [[nodiscard]] Expected<PartFile> open_part(const StagedVersion& version,
                                             std::string_view relative_name);
  [[nodiscard]] Expected<std::optional<ReadFile>> open_complete(
      const StagedVersion& version, std::string_view relative_name) const;
  [[nodiscard]] Expected<bool> is_complete(const StagedVersion& version,
                                           std::string_view relative_name) const;
  [[nodiscard]] Expected<Done> remove_file(const StagedVersion& version,
                                           std::string_view relative_name);
  [[nodiscard]] Expected<Done> remove_part(const StagedVersion& version,
                                           std::string_view relative_name);
  // Before directory handoff, purge unsigned entries from files/ and sync the retained tree.
  [[nodiscard]] Expected<Done> retain_payloads(const StagedVersion& version,
                                               std::span<const std::string> signed_paths);
  // Deletes the bound version and never follows links. Missing directories are allowed.
  // A stale identity cannot delete a different artifact's bound directory.
  [[nodiscard]] Expected<Done> remove_version(const StagedVersion& version);
  // Boot cleanup keeps only the supplied matching in-progress identities.
  [[nodiscard]] Expected<Done> remove_all_except(std::span<const StagedVersion> keep);

  // Keys are single path components. Per-version metadata is outside files/.
  [[nodiscard]] Expected<std::optional<std::string>> read_metadata(const StagedVersion& version,
                                                                   std::string_view key) const;
  [[nodiscard]] Expected<Done> write_metadata(const StagedVersion& version, std::string_view key,
                                              std::string_view contents);
  [[nodiscard]] Expected<Done> remove_metadata(const StagedVersion& version, std::string_view key);

  [[nodiscard]] std::filesystem::path version_dir(const StagedVersion& version) const;
  [[nodiscard]] std::filesystem::path files_dir(const StagedVersion& version) const;
  [[nodiscard]] std::filesystem::path bundle_path(const StagedVersion& version) const;

 private:
  StagingArea(std::filesystem::path directory, detail::StagingFd fd);

  std::filesystem::path directory_;
  detail::StagingFd fd_;
};

}  // namespace phm::runtime::download
