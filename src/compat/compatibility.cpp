// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/compat/compatibility.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>

namespace phm::runtime::compat {
namespace {

std::string feature_list(const std::vector<std::uint32_t>& versions) {
  std::string result = "[";
  for (const auto version : versions) {
    if (result.size() > 1) {
      result += ", ";
    }
    result += std::to_string(version);
  }
  return result + ']';
}

void check_model(const ApplicationDeclaration& app, const ModelDeclaration& model,
                 std::vector<FailedField>& failures) {
  if (model.runtime_contract < app.runtime_contract_min ||
      model.runtime_contract > app.runtime_contract_max) {
    failures.push_back({.field = Field::runtime_contract,
                        .channel = model.channel,
                        .accepted = std::to_string(app.runtime_contract_min) + ".." +
                                    std::to_string(app.runtime_contract_max),
                        .declared = std::to_string(model.runtime_contract)});
  }
  if (std::ranges::find(app.feature_set_versions, model.feature_set_version) ==
      app.feature_set_versions.end()) {
    failures.push_back({.field = Field::feature_set_version,
                        .channel = model.channel,
                        .accepted = feature_list(app.feature_set_versions),
                        .declared = std::to_string(model.feature_set_version)});
  }
}

}  // namespace

std::string_view to_string(Field field) {
  switch (field) {
    case Field::runtime_contract:
      return "runtime_contract";
    case Field::feature_set_version:
      return "feature_set_version";
    case Field::min_os_version:
      return "min_os_version";
  }
  return {};
}

CompatibilityReport check_compatibility(const CompatibilityInput& input) {
  if (!input.application) {
    return {};
  }
  const auto& app = *input.application;
  std::vector<FailedField> failures;
  for (const auto& model : input.models) {
    check_model(app, model, failures);
  }
  if (app.min_os_version > input.image_version) {
    failures.push_back({.field = Field::min_os_version,
                        .channel = app.channel,
                        .accepted = input.image_version.to_string(),
                        .declared = app.min_os_version.to_string()});
  }
  return {.compatible = failures.empty(), .failures = std::move(failures)};
}

CompatibilityInput with_application(CompatibilityInput input, ApplicationDeclaration candidate) {
  input.application = std::move(candidate);
  return input;
}

CompatibilityInput with_model(CompatibilityInput input, ModelDeclaration candidate) {
  const auto existing =
      std::ranges::find(input.models, candidate.channel, &ModelDeclaration::channel);
  if (existing == input.models.end()) {
    input.models.push_back(std::move(candidate));
  } else {
    *existing = std::move(candidate);
  }
  return input;
}

}  // namespace phm::runtime::compat
