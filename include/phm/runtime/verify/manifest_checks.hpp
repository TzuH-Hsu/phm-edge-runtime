// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/result_code.hpp"
#include "phm/runtime/verify/manifest.hpp"
#include "phm/runtime/verify/signature_verifier.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::verify {

enum class CheckStatus : std::uint8_t {
  passed,      // every step run so far passed; go on
  no_action,   // the target is the current artifact: nothing starts, no result is recorded
  redownload,  // step 4, first mismatch: fetch `path` again from byte zero, then check again
  rejected,    // final: `code` holds the rejected_* result code
};

enum class PayloadAttempt : std::uint8_t { initial, clean_refetch };

struct CheckOutcome {
  // Public result fields support aggregate initialization.
  // NOLINTBEGIN(misc-non-private-member-variables-in-classes,readability-redundant-member-init)
  CheckStatus status = CheckStatus::passed;
  std::optional<ResultCode> code;  // set exactly when status == rejected
  std::string path{};              // redownload: the normalised listed path to fetch again;
                                   // rejected: the offending path or entrypoint, if present
  std::string message{};           // for logs; wording not stable

  // NOLINTEND(misc-non-private-member-variables-in-classes,readability-redundant-member-init)

  [[nodiscard]] static CheckOutcome pass();
  [[nodiscard]] static CheckOutcome nothing_to_do();
  [[nodiscard]] static CheckOutcome fetch_again(std::string normalised_path);
  [[nodiscard]] static CheckOutcome reject(ResultCode code, std::string message,
                                           std::string path = {});
  [[nodiscard]] bool is_final() const noexcept { return status == CheckStatus::rejected; }

  friend bool operator==(const CheckOutcome&, const CheckOutcome&) = default;
};

// What the caller knows about the channel being updated.
struct CheckContext {
  std::string channel;  // configured channel name (the target channel)
  ChannelKind kind{};
  std::string artifact_id;  // update::ChannelTarget::artifact_id (#1)
  std::string target_name;  // update::ChannelTarget::name (#1); the signed name must equal it
  Version
      target_version;  // update::ChannelTarget::version (#1); the manifest's version must equal it
  std::optional<Version> current;  // running version; empty when the channel has none
  // Identity of the running version. Versions compare only between packages
  // with the same name, so a minimum upgrade version needs the current name.
  // Defaults support partial aggregate initialization.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::optional<std::string> current_name{};
  std::optional<std::string> current_artifact_id{};
  // NOLINTEND(readability-redundant-member-init)
  std::optional<Version> floor;  // version floor of target_name (#52); empty when none
  // Must be set. Bind the lookup to this channel and artifact_id, and
  // use the supplied version to complete the blocklist identity.
  std::function<bool(const Version&)> is_blocklisted;
  // <staging_dir>/<channel>/<version>/files (#53); unused for the image channel.
  std::filesystem::path files_dir;
};

struct PreDownloadResult {
  CheckOutcome outcome;
  std::optional<SignerInfo> signer;  // set once step 1 passed
  std::optional<Manifest> manifest;  // set once the manifest parsed (inside step 3)
};

class ManifestChecker {
 public:
  // signatures: the step-1 check (#54); image_compatible: update.image_compatible.
  ManifestChecker(const SignatureCheck& signatures, std::string image_compatible);

  // Steps 1 to 3 for a directory channel, before any listed file is fetched.
  // An operational error reports an invalid context or a failed local check.
  [[nodiscard]] Expected<PreDownloadResult> check_before_download(
      std::span<const std::byte> manifest_json, std::span<const std::byte> signature_der,
      const CheckContext& context) const;

  // Step 4 for one completed candidate, before publishing it. Select the entry
  // from the accepted manifest. The caller opens the candidate safely and
  // keeps it stable throughout verification and publication. The checker
  // borrows the readable regular-file descriptor without changing its offset
  // or closing it. Local stat, read and digest failures are operational errors.
  [[nodiscard]] Expected<CheckOutcome> check_staged_file(const ManifestFile& entry, int fd,
                                                         PayloadAttempt attempt) const;

  // Step 4 for an existing directory of completed payloads. The caller owns
  // deletion and refetch and tracks the normalised paths of refetches for
  // this staged identity across restarts. An interrupted refetch continues
  // the same attempt. Missing paths return not_found.
  [[nodiscard]] Expected<CheckOutcome> check_staged_files(
      const Manifest& manifest, const std::filesystem::path& files_dir,
      const std::set<std::string>& refetched) const;

  // Steps 2 and 3 for the image channel, after RAUC verified the bundle (step 1)
  // and before it is installed. An operational error reports an invalid
  // context or failed blocklist lookup.
  [[nodiscard]] Expected<CheckOutcome> check_bundle(const BundleManifest& bundle,
                                                    const CheckContext& context) const;

 private:
  std::reference_wrapper<const SignatureCheck> signatures_;
  std::string image_compatible_;
};

// The accepted application file mode strings.
inline constexpr std::string_view kModeRegular = "0644";
inline constexpr std::string_view kModeExecutable = "0755";

// Check application file modes in manifest order. The first rejection retains
// the file's original path. Model manifests pass.
[[nodiscard]] CheckOutcome check_file_modes(const Manifest& manifest);

// Require a normal-form POSIX relative entrypoint that matches a normalized
// listed path with executable mode. Rejections retain the original entrypoint
// text, if present. Model manifests pass.
[[nodiscard]] CheckOutcome check_entrypoint(const Manifest& manifest);

// Return the exact permission bits for a valid JSON mode string.
[[nodiscard]] std::optional<std::filesystem::perms> parse_file_mode(
    const std::optional<RawField>& mode);

}  // namespace phm::runtime::verify
