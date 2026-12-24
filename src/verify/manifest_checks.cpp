// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/verify/manifest_checks.hpp"

#include <map>
#include <new>
#include <optional>
#include <string_view>
#include <utility>

#include "verify/manifest_json.hpp"
#include "verify/staged_files.hpp"

namespace phm::runtime::verify {
namespace {

constexpr bool is_directory_kind(ChannelKind kind) {
  return kind == ChannelKind::application || kind == ChannelKind::model;
}

CheckOutcome check_layer(std::string_view layer, const SignerInfo& signer, ChannelKind kind) {
  const bool is_app = kind == ChannelKind::application;
  const std::string_view expected_layer = is_app ? "app" : "model";
  const std::string_view expected_cn = is_app ? "phm-release-app" : "phm-release-model";
  if (layer != expected_layer) {
    return CheckOutcome::reject(ResultCode::rejected_channel,
                                "signed layer differs from target kind");
  }
  if (signer.channel != expected_cn) {
    return CheckOutcome::reject(ResultCode::rejected_channel,
                                "release certificate CN differs from target layer");
  }
  return CheckOutcome::pass();
}

// What a verified manifest declares about itself. A bundle has no name here.
struct SignedIdentity {
  std::optional<std::string_view> name;
  Version version;
  std::optional<Version> min_upgrade_from;
};

bool is_current(const SignedIdentity& declared, const CheckContext& context) {
  if (context.current_artifact_id) {
    return *context.current_artifact_id == context.artifact_id;
  }
  return context.current == declared.version &&
         (!declared.name || context.current_name == declared.name);
}

Expected<CheckOutcome> check_upgrade_path(const SignedIdentity& declared,
                                          const CheckContext& context) {
  if (!declared.min_upgrade_from || !context.current) {
    return CheckOutcome::pass();
  }
  if (declared.name) {
    if (!context.current_name) {
      return make_error(Errc::not_found,
                        "min_upgrade_from needs the name of the current package, which is unknown");
    }
    if (*context.current_name != *declared.name) {
      return CheckOutcome::pass();
    }
  }
  if (*context.current < *declared.min_upgrade_from) {
    return CheckOutcome::reject(ResultCode::rejected_upgrade_path,
                                "current version is below min_upgrade_from");
  }
  return CheckOutcome::pass();
}

Expected<CheckOutcome> examine_version(const SignedIdentity& declared,
                                       const CheckContext& context) {
  if (declared.name && *declared.name != context.target_name) {
    return CheckOutcome::reject(ResultCode::rejected_manifest,
                                "signed name differs from target name");
  }
  if (declared.version != context.target_version) {
    return CheckOutcome::reject(ResultCode::rejected_manifest,
                                "signed version differs from target version");
  }
  if (is_current(declared, context)) {
    return CheckOutcome::nothing_to_do();
  }
  if (context.floor && declared.version < *context.floor) {
    return CheckOutcome::reject(ResultCode::rejected_downgrade,
                                "version is below the recorded floor");
  }
  if (context.is_blocklisted(declared.version)) {
    return CheckOutcome::reject(ResultCode::rejected_blacklisted, "target is blocklisted");
  }
  return check_upgrade_path(declared, context);
}

Expected<CheckOutcome> check_version(const SignedIdentity& declared, const CheckContext& context) {
  try {
    return examine_version(declared, context);
  } catch (const std::bad_alloc&) {
    throw;
  } catch (...) {
    return make_error(Errc::io_failed, "blocklist lookup failed");
  }
}

bool reserved_metadata(std::string_view path) {
  const auto first_component = path.substr(0, path.find('/'));
  return first_component == "manifest.json" || first_component == "manifest.json.sig";
}

using ListedPaths = std::map<std::string, std::string_view, std::less<>>;

// Returns the written path of a conflicting ancestor, exact match or descendant.
std::optional<std::string_view> conflict(const ListedPaths& paths, const std::string& path) {
  for (auto separator = path.find('/'); separator != std::string::npos;
       separator = path.find('/', separator + 1)) {
    const auto ancestor = paths.find(std::string_view(path).substr(0, separator));
    if (ancestor != paths.end()) {
      return ancestor->second;
    }
  }
  const auto exact = paths.find(path);
  if (exact != paths.end()) {
    return exact->second;
  }
  const std::string prefix = path + '/';
  const auto child = paths.lower_bound(prefix);
  if (child != paths.end() && child->first.starts_with(prefix)) {
    return child->second;
  }
  return std::nullopt;
}

CheckOutcome bad_path(std::string_view path, std::string message) {
  return CheckOutcome::reject(ResultCode::rejected_manifest, std::move(message), std::string(path));
}

Expected<CheckOutcome> check_part_paths(const ListedPaths& paths,
                                        const std::filesystem::path& files_dir) {
  for (const auto& [path, written] : paths) {
    const std::string partial = path + ".part";
    if (const auto listed_conflict = conflict(paths, partial)) {
      return bad_path(*listed_conflict, "listed path conflicts with a partial download path");
    }
    const auto link = listed_path_has_symlink(files_dir, partial);
    if (!link) {
      return Unexpected<Error>{link.error()};
    }
    if (link.value()) {
      return bad_path(written, "partial download path contains a symbolic link");
    }
  }
  return CheckOutcome::pass();
}

Expected<CheckOutcome> check_paths(const Manifest& manifest, const CheckContext& context) {
  ListedPaths paths;
  for (const auto& file : manifest.files) {
    const auto normal = normalise_listed_path(file.path);
    if (!normal || (context.kind == ChannelKind::model && *normal != file.path) ||
        reserved_metadata(*normal)) {
      return bad_path(file.path, "unacceptable listed path");
    }
    if (!paths.emplace(*normal, file.path).second) {
      return bad_path(file.path, "duplicate normalised path");
    }
  }
  for (const auto& [normal, written] : paths) {
    const std::string prefix = normal + '/';
    const auto child = paths.lower_bound(prefix);
    if (child != paths.end() && child->first.starts_with(prefix)) {
      return bad_path(written, "listed file is also a directory prefix");
    }
    const auto link = listed_path_has_symlink(context.files_dir, normal);
    if (!link) {
      return Unexpected<Error>{link.error()};
    }
    if (link.value()) {
      return bad_path(written, "listed path contains a symbolic link");
    }
  }
  return check_part_paths(paths, context.files_dir);
}

Expected<CheckOutcome> check_payload_metadata(const Manifest& manifest,
                                              const CheckContext& context) {
  auto paths = check_paths(manifest, context);
  if (!paths || paths.value().status != CheckStatus::passed ||
      context.kind != ChannelKind::application) {
    return paths;
  }
  auto modes = check_file_modes(manifest);
  if (modes.is_final()) {
    return modes;
  }
  return check_entrypoint(manifest);
}

}  // namespace

CheckOutcome CheckOutcome::pass() { return {}; }

CheckOutcome CheckOutcome::nothing_to_do() {
  return {.status = CheckStatus::no_action, .code = std::nullopt};
}

CheckOutcome CheckOutcome::fetch_again(std::string normalised_path) {
  return {
      .status = CheckStatus::redownload, .code = std::nullopt, .path = std::move(normalised_path)};
}

CheckOutcome CheckOutcome::reject(ResultCode code, std::string message, std::string path) {
  return {.status = CheckStatus::rejected,
          .code = code,
          .path = std::move(path),
          .message = std::move(message)};
}

ManifestChecker::ManifestChecker(const SignatureCheck& signatures, std::string image_compatible)
    : signatures_(signatures), image_compatible_(std::move(image_compatible)) {}

Expected<PreDownloadResult> ManifestChecker::check_before_download(
    std::span<const std::byte> manifest_json, std::span<const std::byte> signature_der,
    const CheckContext& context) const {
  if (!is_directory_kind(context.kind) || context.channel.empty() || !context.is_blocklisted ||
      context.target_name.empty() || context.files_dir.empty()) {
    return make_error(Errc::invalid_argument, "invalid directory manifest check context");
  }

  auto signature = signatures_.get().verify(manifest_json, signature_der);
  if (!signature) {
    return PreDownloadResult{
        .outcome = CheckOutcome::reject(ResultCode::rejected_signature, signature.error().message),
        .signer = std::nullopt,
        .manifest = std::nullopt};
  }
  auto signer = std::move(signature).value();
  // View the signed byte range as characters without changing the input.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const auto* data = reinterpret_cast<const char*>(manifest_json.data());
  const auto bytes =
      manifest_json.empty() ? std::string_view{} : std::string_view(data, manifest_json.size());
  const auto json = detail::parse_manifest_json(bytes);
  if (!json) {
    return PreDownloadResult{
        .outcome = CheckOutcome::reject(ResultCode::rejected_manifest, json.error().message),
        .signer = std::move(signer),
        .manifest = std::nullopt};
  }
  const auto layer = detail::parse_layer(json.value());
  if (!layer) {
    return PreDownloadResult{
        .outcome = CheckOutcome::reject(ResultCode::rejected_manifest, layer.error().message),
        .signer = std::move(signer),
        .manifest = std::nullopt};
  }
  auto layer_outcome = check_layer(layer.value(), signer, context.kind);
  if (layer_outcome.is_final()) {
    return PreDownloadResult{
        .outcome = std::move(layer_outcome), .signer = std::move(signer), .manifest = std::nullopt};
  }

  auto manifest = detail::parse_manifest_fields(json.value(), layer.value(), context.kind);
  if (!manifest) {
    const auto code = manifest.error().code == Errc::unsupported_format
                          ? ResultCode::rejected_incompatible
                          : ResultCode::rejected_manifest;
    return PreDownloadResult{.outcome = CheckOutcome::reject(code, manifest.error().message),
                             .signer = std::move(signer),
                             .manifest = std::nullopt};
  }
  auto outcome = check_version({.name = manifest.value().name,
                                .version = manifest.value().version,
                                .min_upgrade_from = manifest.value().min_upgrade_from},
                               context);
  if (outcome && outcome.value().status == CheckStatus::passed) {
    outcome = check_payload_metadata(manifest.value(), context);
  }
  if (!outcome) {
    return Unexpected<Error>{outcome.error()};
  }
  return PreDownloadResult{.outcome = std::move(outcome).value(),
                           .signer = std::move(signer),
                           .manifest = std::move(manifest).value()};
}

Expected<CheckOutcome> ManifestChecker::check_bundle(const BundleManifest& bundle,
                                                     const CheckContext& context) const {
  if (context.kind != ChannelKind::image || context.channel.empty() || !context.is_blocklisted) {
    return make_error(Errc::invalid_argument, "invalid image manifest check context");
  }
  if (bundle.compatible != image_compatible_) {
    return CheckOutcome::reject(ResultCode::rejected_channel,
                                "bundle compatible differs from image_compatible");
  }

  const auto version = Version::parse(bundle.version);
  if (!version) {
    return CheckOutcome::reject(ResultCode::rejected_manifest, "invalid bundle version");
  }
  const auto minimum =
      bundle.min_upgrade_from ? Version::parse(*bundle.min_upgrade_from) : std::nullopt;
  if (bundle.min_upgrade_from && !minimum) {
    return CheckOutcome::reject(ResultCode::rejected_manifest, "invalid bundle min_upgrade_from");
  }
  return check_version({.name = std::nullopt, .version = *version, .min_upgrade_from = minimum},
                       context);
}

}  // namespace phm::runtime::verify
