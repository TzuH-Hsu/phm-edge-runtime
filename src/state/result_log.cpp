// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/state/result_log.hpp"

#include <string_view>
#include <utility>

namespace phm::runtime::state {
namespace {

constexpr std::string_view kFrozen = "frozen";

}  // namespace

Expected<StateDocument> ResultLog::append(StateDocument document, NewResult result, WallTime at) {
  const bool matches =
      result.code == ResultCode::rolled_back ? result.detail == kFrozen : !result.detail;
  if (!matches) {
    return make_error(Errc::invalid_argument, "the detail does not match the result code " +
                                                  std::string{to_string(result.code)});
  }
  document.unacknowledged_results.push_back({.id = document.next_result_id,
                                             .channel = std::move(result.channel),
                                             .artifact_id = std::move(result.artifact_id),
                                             .version = result.version,
                                             .code = result.code,
                                             .detail = std::move(result.detail),
                                             .at = at});
  ++document.next_result_id;
  return document;
}

StateDocument ResultLog::acknowledge(StateDocument document, std::uint64_t acknowledged_result_id) {
  if (acknowledged_result_id > document.acknowledged_result_id &&
      acknowledged_result_id < document.next_result_id) {
    document.acknowledged_result_id = acknowledged_result_id;
    std::erase_if(document.unacknowledged_results,
                  [&](const ResultRecord& record) { return record.id <= acknowledged_result_id; });
  }
  return document;
}

}  // namespace phm::runtime::state
