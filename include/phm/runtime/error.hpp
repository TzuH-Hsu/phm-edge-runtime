// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "phm/runtime/result.hpp"

namespace phm::runtime {

enum class Errc : std::uint8_t {
  invalid_argument,         // a caller passed a value outside the documented range
  config_missing,           // a required setting is absent; message names the key
  config_invalid,           // a setting has the wrong type or range; message names the key
  not_found,                // a file or entry the call needs does not exist
  io_failed,                // open, read, write, fsync, rename, socket or process call failed
  parse_failed,             // content is not in the format it must have
  unsupported_format,       // a format_version this reader cannot read at all
  external_command_failed,  // a child process did not start, timed out or exited non-zero
  network_failed,           // a transfer failed
  busy,                     // the resource is held by another process
  edge_not_active,          // the update source denied the device identity
};

// "invalid_argument", "config_missing", ... (the enumerator names).
[[nodiscard]] std::string_view to_string(Errc code);

struct Error {
  Errc code;
  // Explicit default supports partial aggregate initialization.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::string message{};  // for logs; wording not stable
};

template <typename T>
using Expected = Result<T, Error>;

// Value of Expected<Done> for calls that return nothing.
struct Done {};

[[nodiscard]] inline Unexpected<Error> make_error(Errc code, std::string message) {
  return Unexpected<Error>{Error{.code = code, .message = std::move(message)}};
}

}  // namespace phm::runtime
