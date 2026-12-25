// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "phm/runtime/download/http_transport.hpp"
#include "phm/runtime/download/staging.hpp"

namespace phm::runtime::download::detail {

// A file within the current synchronous staging transaction.
// NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
struct TransferFile {
  const StagedVersion& version;
  std::string_view name;
  const std::string& url;
  std::optional<std::uint64_t> signed_size;
};

// NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

enum class TransferStatus : std::uint8_t { complete, existing, unavailable, retry_from_zero };

// Prefix metadata is keyed by file name and stored outside the payload tree.
[[nodiscard]] std::string file_key(std::string_view prefix, std::string_view name);
[[nodiscard]] Expected<TransferStatus> fetch_candidate(HttpTransport& http, StagingArea& staging,
                                                       const TransferFile& file, PartFile& part,
                                                       bool local_empty, const Progress& eligible,
                                                       const std::stop_token& stop);

}  // namespace phm::runtime::download::detail
