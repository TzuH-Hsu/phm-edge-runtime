// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "phm/runtime/download/downloader.hpp"

namespace phm::runtime::download::detail {

struct PendingDownload {
  StagedVersion version;
  std::optional<ResultCode> code;
  std::string path;
  std::uint64_t revision;
};

// Read under the state lock so a just-renamed state is synced before cleanup.
[[nodiscard]] Expected<std::optional<PendingDownload>> pending_download(state::StateStore& store,
                                                                        std::string_view channel);
[[nodiscard]] Expected<Done> save_pending_download(state::StateStore& store,
                                                   const StagedVersion& version,
                                                   std::optional<ResultCode> code,
                                                   std::string_view path);
[[nodiscard]] Expected<Done> consume_pending_download(state::StateStore& store,
                                                      const PendingDownload& pending,
                                                      const TerminalCommit& commit);

}  // namespace phm::runtime::download::detail
