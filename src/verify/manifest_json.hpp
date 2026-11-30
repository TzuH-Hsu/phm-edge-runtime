// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <nlohmann/json.hpp>
#include <phm/runtime/verify/manifest.hpp>
#include <string>
#include <string_view>

namespace phm::runtime::verify::detail {

[[nodiscard]] Expected<nlohmann::json> parse_manifest_json(std::string_view json);
[[nodiscard]] Expected<std::string> parse_layer(const nlohmann::json& object);
[[nodiscard]] Expected<Manifest> parse_manifest_fields(const nlohmann::json& object,
                                                       const std::string& layer, ChannelKind kind);

}  // namespace phm::runtime::verify::detail
