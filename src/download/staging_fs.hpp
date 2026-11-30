// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <sys/stat.h>

#include <cerrno>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/download/staging.hpp"

namespace phm::runtime::download::detail {

template <typename Call>
auto retry_interrupted(Call call) {
  auto result = call();
  while (result == -1 && errno == EINTR) {
    result = call();
  }
  return result;
}

[[nodiscard]] Unexpected<Error> staging_error(std::string_view operation, int error);
[[nodiscard]] Expected<Done> sync_fd(int fd);
[[nodiscard]] Expected<StagingFd> open_directory(int parent, const char* name, bool create);
[[nodiscard]] Expected<std::optional<struct stat>> inspect_entry(int parent, const char* name);
[[nodiscard]] Expected<struct stat> inspect_fd(int fd);
[[nodiscard]] Expected<struct stat> inspect_regular_fd(int fd);
[[nodiscard]] Expected<StagingFd> open_regular(int parent, const char* name, int flags,
                                               mode_t mode = 0);
[[nodiscard]] Expected<std::vector<std::string>> list_entries(int fd);
[[nodiscard]] Expected<Done> remove_entry(int parent, const char* name);
[[nodiscard]] Expected<Done> remove_tree(int parent, const char* name);
[[nodiscard]] Expected<std::optional<std::string>> read_text(int parent, const char* name);
[[nodiscard]] Expected<Done> write_text(int parent, const char* name, std::string_view contents);
[[nodiscard]] Expected<std::size_t> write_bytes(int fd, std::span<const std::byte> bytes);
[[nodiscard]] bool is_safe_component(std::string_view component);

}  // namespace phm::runtime::download::detail
