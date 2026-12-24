// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/version.hpp"

namespace phm::runtime::verify {

// A JSON member kept as written, so that a later step can judge it (#74).
struct RawField {
  bool is_string = false;
  std::string text;  // the string's value when is_string; otherwise the compact JSON
                     // text of the value, for example 755 or null

  friend bool operator==(const RawField&, const RawField&) = default;
};

struct ManifestFile {
  std::string path;                   // as written; normalised and judged in step 3
  std::string sha256;                 // 64 lower-case hexadecimal digits
  std::optional<std::uint64_t> size;  // signed byte count, absent for models
  std::optional<RawField> mode;       // application manifests only; judged in step 3 (#74)

  friend bool operator==(const ManifestFile&, const ManifestFile&) = default;
};

struct ContractRange {  // inclusive, 1 <= min <= max
  std::uint32_t min = 0;
  std::uint32_t max = 0;

  friend bool operator==(const ContractRange&, const ContractRange&) = default;
};

struct ApplicationFields {
  ContractRange runtime_contract;
  std::vector<std::uint32_t> feature_set_version;  // non-empty, each >= 1
  Version min_os_version;
  std::optional<RawField> entrypoint;  // judged in step 3 (#74)

  friend bool operator==(const ApplicationFields&, const ApplicationFields&) = default;
};

struct ModelFields {
  std::uint32_t runtime_contract = 0;     // >= 1
  std::uint32_t feature_set_version = 0;  // >= 1

  friend bool operator==(const ModelFields&, const ModelFields&) = default;
};

// manifest.json of a directory channel (application or model).
struct Manifest {
  std::string channel;
  std::string name;  // signed release name: `name`, or `model.model_id` for a model
  Version version;
  std::vector<ManifestFile> files;          // in manifest order
  std::optional<Version> min_upgrade_from;  // absent or null: no requirement
  std::variant<ApplicationFields, ModelFields> fields;

  friend bool operator==(const Manifest&, const Manifest&) = default;
};

// The values of a RAUC bundle manifest the checks read, as RAUC reports them
// (filled by #58 from `rauc info --output-format=json`).
struct BundleManifest {
  std::string compatible;                       // [update] compatible
  std::string version;                          // [update] version, as written
  std::optional<std::string> min_upgrade_from;  // [meta.update] min_upgrade_from, as written

  friend bool operator==(const BundleManifest&, const BundleManifest&) = default;
};

// Parses manifest.json for a channel of the given kind (application or model).
// Errors: parse_failed for invalid JSON or members (the message names the member),
// unsupported_format for a valid but unsupported model schema_version, and
// invalid_argument for a channel kind without a directory manifest.
[[nodiscard]] Expected<Manifest> parse_manifest(std::string_view json, ChannelKind kind);

// The normalised form of a listed path, or empty when the path is not acceptable
// (see "Paths" below). Used for listed paths and for entrypoint (#74).
[[nodiscard]] std::optional<std::string> normalise_listed_path(std::string_view path);

}  // namespace phm::runtime::verify
