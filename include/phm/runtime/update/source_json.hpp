// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>

#include "phm/runtime/error.hpp"
#include "phm/runtime/update/source.hpp"

namespace phm::runtime::update {

// The query object written to the source command's standard input; one line, UTF-8, ends with "\n".
[[nodiscard]] std::string encode_target_query(const TargetQuery& query);

// Decodes the answer read from the source command's standard output.
// Errors: parse_failed (not JSON, wrong types, a bad version, a missing
// required member, two targets for one channel), or edge_not_active for the
// dedicated {"error":"edge_not_active"} response.
[[nodiscard]] Expected<TargetAnswer> decode_target_answer(std::string_view json);

}  // namespace phm::runtime::update
