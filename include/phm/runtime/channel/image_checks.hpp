// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <optional>

#include "phm/runtime/channel/rauc_client.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/verify/manifest.hpp"
#include "phm/runtime/verify/manifest_checks.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::channel {

struct ImageBundleCheck {
  verify::CheckOutcome outcome;
  std::optional<verify::BundleManifest> manifest;  // empty when RAUC refused the bundle
};

// Everything that has to pass before an image bundle is installed. RAUC checks
// the signature, then `checker` checks the bundle manifest. Changes no slot.
// Only `info` of the client is called. Its errors are returned: they do not
// judge the bundle, so do not block it for them.
[[nodiscard]] Expected<ImageBundleCheck> check_image_bundle(RaucClient& rauc,
                                                            const verify::ManifestChecker& checker,
                                                            const std::filesystem::path& bundle,
                                                            const verify::CheckContext& context);

// IMAGE_VERSION from an os-release file (update.image_version_file).
// io_failed: the file cannot be read. parse_failed: the key is missing or is
// not MAJOR.MINOR.PATCH.
[[nodiscard]] Expected<Version> read_image_version(const std::filesystem::path& os_release);

}  // namespace phm::runtime::channel
