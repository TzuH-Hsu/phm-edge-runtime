// SPDX-License-Identifier: Apache-2.0
#include <algorithm>

#include "phm/runtime/verify/manifest_checks.hpp"

namespace phm::runtime::verify {

std::optional<std::filesystem::perms> parse_file_mode(const std::optional<RawField>& mode) {
  using std::filesystem::perms;
  constexpr auto regular =
      perms::owner_read | perms::owner_write | perms::group_read | perms::others_read;
  constexpr auto executable = regular | perms::owner_exec | perms::group_exec | perms::others_exec;
  if (!mode || !mode->is_string) {
    return std::nullopt;
  }
  if (mode->text == kModeRegular) {
    return regular;
  }
  if (mode->text == kModeExecutable) {
    return executable;
  }
  return std::nullopt;
}

CheckOutcome check_file_modes(const Manifest& manifest) {
  if (std::holds_alternative<ModelFields>(manifest.fields)) {
    return CheckOutcome::pass();
  }

  for (std::size_t index = 0; index < manifest.files.size(); ++index) {
    const auto& file = manifest.files.at(index);
    if (!parse_file_mode(file.mode)) {
      return CheckOutcome::reject(
          ResultCode::rejected_manifest,
          "files[" + std::to_string(index) + R"(].mode must be the JSON string "0644" or "0755")",
          file.path);
    }
  }
  return CheckOutcome::pass();
}

CheckOutcome check_entrypoint(const Manifest& manifest) {
  const auto* app = std::get_if<ApplicationFields>(&manifest.fields);
  if (app == nullptr) {
    return CheckOutcome::pass();
  }

  const auto& entrypoint = app->entrypoint;
  if (!entrypoint) {
    return CheckOutcome::reject(ResultCode::rejected_manifest, "entrypoint is required");
  }

  const auto& path = entrypoint->text;
  if (!entrypoint->is_string || normalise_listed_path(path) != path) {
    return CheckOutcome::reject(
        ResultCode::rejected_manifest,
        "entrypoint must be a JSON string containing a normal-form POSIX relative path", path);
  }

  const auto file = std::ranges::find_if(manifest.files, [&path](const ManifestFile& listed) {
    return normalise_listed_path(listed.path) == path;
  });
  if (file == manifest.files.end()) {
    return CheckOutcome::reject(ResultCode::rejected_manifest, "entrypoint is not a listed path",
                                path);
  }
  if (!file->mode || !file->mode->is_string || file->mode->text != kModeExecutable) {
    return CheckOutcome::reject(ResultCode::rejected_manifest,
                                "entrypoint must name a listed file with mode \"0755\"", path);
  }
  return CheckOutcome::pass();
}

}  // namespace phm::runtime::verify
