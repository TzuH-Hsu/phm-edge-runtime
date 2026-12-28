// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace phm::runtime {

enum class ChannelKind : std::uint8_t { image, application, model };

// "image", "application", "model" (the values of "kind" in update.channels).
[[nodiscard]] std::string_view to_string(ChannelKind kind);
[[nodiscard]] std::optional<ChannelKind> parse_channel_kind(std::string_view text);

}  // namespace phm::runtime
