// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <functional>

#include "phm/runtime/verify/signature_verifier.hpp"

namespace phm::runtime::verify::detail {

bool valid_spki(std::string_view id);

// Hold the stable sidecar lock throughout read, validation, merge and commit.
Expected<DenyPolicy> commit_policy(const std::filesystem::path& path, PolicyOpen mode,
                                   const std::function<Expected<Done>(DenyPolicy&)>& merge);

}  // namespace phm::runtime::verify::detail
