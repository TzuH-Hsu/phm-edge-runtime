// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <string_view>

#include "phm/runtime/error.hpp"

namespace phm::runtime::verify {

// Check the staging directory itself and each existing component of a
// normalised listed path. An absent component ends the check.
[[nodiscard]] Expected<bool> listed_path_has_symlink(const std::filesystem::path& files_dir,
                                                     std::string_view normalised_path);

}  // namespace phm::runtime::verify
