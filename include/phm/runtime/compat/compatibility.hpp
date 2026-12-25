// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "phm/runtime/config/settings.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::verify {
struct Manifest;  // #55
}  // namespace phm::runtime::verify

namespace phm::runtime::compat {

// What an application version declares (application manifest, #55).
struct ApplicationDeclaration {
  std::string channel;  // configured channel name, e.g. "app"
  Version version;
  std::uint32_t runtime_contract_min = 0;           // "runtime_contract": {"min": ..., "max": ...}
  std::uint32_t runtime_contract_max = 0;           // inclusive
  std::vector<std::uint32_t> feature_set_versions;  // "feature_set_version": [...], non-empty
  Version min_os_version;

  friend bool operator==(const ApplicationDeclaration&, const ApplicationDeclaration&) = default;
};

// What a model version needs (model manifest, #55).
struct ModelDeclaration {
  std::string channel;  // configured channel name, e.g. "model"
  Version version;
  std::uint32_t runtime_contract = 0;     // top-level positive integer
  std::uint32_t feature_set_version = 0;  // input.feature_contract.feature_set_version

  friend bool operator==(const ModelDeclaration&, const ModelDeclaration&) = default;
};

// One combination to check. A channel without a current version is simply absent.
struct CompatibilityInput {
  Version image_version;                              // the running image; always known
  std::optional<ApplicationDeclaration> application;  // empty: no application installed
  std::vector<ModelDeclaration> models;  // one per model channel with a current version

  friend bool operator==(const CompatibilityInput&, const CompatibilityInput&) = default;
};

// The declared field that failed. to_string gives the manifest field name.
enum class Field : std::uint8_t {
  runtime_contract,     // "runtime_contract"
  feature_set_version,  // "feature_set_version"
  min_os_version,       // "min_os_version"
};
[[nodiscard]] std::string_view to_string(Field field);

struct FailedField {
  Field field;
  std::string channel;   // model channel, or application channel for min_os_version
  std::string accepted;  // range, feature list, or running image version
  std::string declared;  // what `channel` declares: "5", "7", or "4.1.0"

  friend bool operator==(const FailedField&, const FailedField&) = default;
};

struct CompatibilityReport {
  bool compatible = true;             // true exactly when failures is empty
  std::vector<FailedField> failures;  // contract and feature per model, then minimum OS

  friend bool operator==(const CompatibilityReport&, const CompatibilityReport&) = default;
};

// The check itself. Pure: no I/O, no clock, no state; never fails.
[[nodiscard]] CompatibilityReport check_compatibility(const CompatibilityInput& input);

// The same input with one channel's declaration replaced by a candidate's (verification).
// with_model replaces the entry with the same channel name, or appends one.
[[nodiscard]] CompatibilityInput with_application(CompatibilityInput input,
                                                  ApplicationDeclaration candidate);
[[nodiscard]] CompatibilityInput with_model(CompatibilityInput input, ModelDeclaration candidate);

// Declarations from a manifest already parsed and accepted by #55 (verify::parse_manifest).
// A manifest without the fields of its kind -> Errc::invalid_argument.
[[nodiscard]] Expected<ApplicationDeclaration> application_declaration(
    std::string channel, const verify::Manifest& manifest);
[[nodiscard]] Expected<ModelDeclaration> model_declaration(std::string channel,
                                                           const verify::Manifest& manifest);

// Builds the input from the active manifests on disk, without the application running.
// Reads the manifest.json of the package each current link selects. The link is
// exactly versions/<name>-<version>, as the signed name and version spell it.
// Image channels are skipped, and image_version is the caller's running version.
// For a verified candidate, pass the other channels and overlay the candidate.
// Only an absent current link omits a directory channel.
[[nodiscard]] Expected<CompatibilityInput> read_active_input(
    std::span<const config::ChannelSettings> channels, const Version& image_version);

}  // namespace phm::runtime::compat
