// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/image_checks.hpp"

#include <fstream>
#include <string>
#include <string_view>
#include <utility>

namespace phm::runtime::channel {
namespace {

std::string_view without_quotes(std::string_view value) {
  const bool is_quoted = value.size() >= 2 && value.front() == value.back() &&
                         (value.front() == '"' || value.front() == '\'');
  return is_quoted ? value.substr(1, value.size() - 2) : value;
}

}  // namespace

Expected<ImageBundleCheck> check_image_bundle(RaucClient& rauc,
                                              const verify::ManifestChecker& checker,
                                              const std::filesystem::path& bundle,
                                              const verify::CheckContext& context) {
  auto info = rauc.info(bundle);
  if (!info) {
    return Unexpected{info.error()};
  }
  auto manifest = std::move(info).value();
  if (!manifest) {
    return ImageBundleCheck{.outcome = verify::CheckOutcome::reject(
                                ResultCode::rejected_signature, "RAUC refused the bundle"),
                            .manifest = {}};
  }
  auto outcome = checker.check_bundle(*manifest, context);
  if (!outcome) {
    return Unexpected{outcome.error()};
  }
  return ImageBundleCheck{.outcome = std::move(outcome).value(), .manifest = std::move(manifest)};
}

Expected<Version> read_image_version(const std::filesystem::path& os_release) {
  std::ifstream file{os_release};
  if (!file) {
    return make_error(Errc::io_failed, "cannot read " + os_release.string());
  }
  constexpr std::string_view kKey = "IMAGE_VERSION=";
  std::optional<Version> version;
  bool is_present = false;
  // As in a shell, the last assignment counts.
  for (std::string line; std::getline(file, line);) {
    if (line.starts_with(kKey)) {
      is_present = true;
      version = Version::parse(without_quotes(std::string_view{line}.substr(kKey.size())));
    }
  }
  if (file.bad()) {
    return make_error(Errc::io_failed, "cannot read " + os_release.string());
  }
  if (!version) {
    return make_error(Errc::parse_failed, os_release.string() + (is_present
                                                                     ? ": invalid IMAGE_VERSION"
                                                                     : ": no IMAGE_VERSION"));
  }
  return *version;
}

}  // namespace phm::runtime::channel
