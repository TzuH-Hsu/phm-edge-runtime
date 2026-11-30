// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/download/backoff.hpp"
#include "phm/runtime/download/http_transport.hpp"
#include "phm/runtime/download/registration.hpp"
#include "phm/runtime/download/staging.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/state/state_store.hpp"
#include "phm/runtime/update/source.hpp"
#include "phm/runtime/verify/manifest_checks.hpp"

namespace phm::runtime::download {

struct ListedFile {
  std::string path;
  std::optional<std::uint64_t> size;
};

struct ManifestPair {
  std::filesystem::path manifest;
  std::filesystem::path signature;
};

struct ManifestDecision {
  std::optional<ResultCode> rejection;
  std::vector<ListedFile> files;
  bool no_action = false;
};

// Keep the stateless interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class ManifestGate {
 public:
  virtual ~ManifestGate() = default;
  // Authenticate the pair and run the manifest, path and application checks
  // before returning any listed files.
  [[nodiscard]] virtual Expected<ManifestDecision> check_manifest(
      const update::ChannelTarget& target, const ManifestPair& pair) = 0;
  // Check the accepted signed entry against the exact open candidate.
  [[nodiscard]] virtual Expected<verify::CheckOutcome> check_file(
      const update::ChannelTarget& target, const ListedFile& entry, int fd,
      verify::PayloadAttempt attempt) = 0;
};

enum class StageStatus : std::uint8_t {
  staged,
  rejected,
  pending_terminal,  // A different target on this channel has a result awaiting handoff.
  no_action,
  not_in_service,
  waiting_backoff,
  stopped,
};

struct StageOutcome {
  StageStatus status = StageStatus::staged;
  // Defaults support status-only aggregate initialization.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<ResultCode> rejection{};
  std::string path{};
  // NOLINTEND(readability-redundant-member-init)
};

struct TerminalDownload {
  StagedVersion version;
  ResultCode code;
  std::string path;        // Local diagnostic. The result detail is empty.
  std::uint64_t revision;  // Identifies this terminal transition across restarts.
  friend bool operator==(const TerminalDownload&, const TerminalDownload&) = default;
};

// Append the result and apply its blocklist rule in the returned document.
// May run with the state lock held. Do not perform external side effects.
using TerminalCommit = std::function<Expected<state::StateDocument>(const state::StateDocument&,
                                                                    const TerminalDownload&)>;

// Use from one update thread. Run recover_terminal for each channel at boot
// and hand off a recovered rejection before starting another download.
class Downloader {
 public:
  Downloader(HttpTransport& http, const DownloadEndpoint& endpoint, StagingArea& staging,
             RegistrationGate& registration, Backoff& backoff, state::StateStore& state,
             const Clock& clock);
  ~Downloader();
  Downloader(const Downloader&) = delete;
  Downloader& operator=(const Downloader&) = delete;
  Downloader(Downloader&&) = delete;
  Downloader& operator=(Downloader&&) = delete;

  [[nodiscard]] Expected<StageOutcome> stage_directory_target(const update::ChannelTarget& target,
                                                              ManifestGate& gate,
                                                              const std::stop_token& stop);
  [[nodiscard]] Expected<StageOutcome> stage_image_target(const update::ChannelTarget& target,
                                                          const std::stop_token& stop);
  [[nodiscard]] Expected<Done> discard(const update::ChannelTarget& target);

  // Complete pending cleanup before making a rejection available to the caller.
  // Use after rejected or pending_terminal to obtain the exact result identity.
  [[nodiscard]] Expected<std::optional<TerminalDownload>> recover_terminal(
      std::string_view channel);
  // Atomically commit the result and consume the terminal transition. Replaying
  // an already consumed outcome is harmless.
  [[nodiscard]] Expected<Done> accept_terminal(const TerminalDownload& terminal,
                                               const TerminalCommit& commit);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace phm::runtime::download
