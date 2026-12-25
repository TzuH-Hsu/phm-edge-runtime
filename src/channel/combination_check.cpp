// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/combination_check.hpp"

#include <algorithm>
#include <utility>

#include "compat/active_input.hpp"

namespace phm::runtime::channel {
namespace {

Expected<Done> add_package(compat::CompatibilityInput& input,
                           const config::ChannelSettings& channel, const PackageRef& package) {
  const auto manifest = compat::read_package_manifest(channel, package);
  if (!manifest) {
    return Unexpected{manifest.error()};
  }
  if (channel.kind == ChannelKind::application) {
    auto declaration = compat::application_declaration(channel.name, manifest.value());
    if (!declaration) {
      return Unexpected{declaration.error()};
    }
    input.application = std::move(declaration).value();
    return Done{};
  }
  auto declaration = compat::model_declaration(channel.name, manifest.value());
  if (!declaration) {
    return Unexpected{declaration.error()};
  }
  input.models.push_back(std::move(declaration).value());
  return Done{};
}

}  // namespace

ManifestCombinationCheck::ManifestCombinationCheck(std::vector<config::ChannelSettings> channels,
                                                   Version image_version)
    : channels_{std::move(channels)}, image_version_{image_version} {}

Expected<compat::CompatibilityReport> ManifestCombinationCheck::check(
    const PackageCombination& packages) {
  compat::CompatibilityInput input{
      .image_version = image_version_, .application = {}, .models = {}};
  for (const auto& [name, package] : packages) {
    const auto channel = std::ranges::find(channels_, name, &config::ChannelSettings::name);
    if (channel == channels_.end() || channel->kind == ChannelKind::image) {
      return make_error(Errc::invalid_argument, "not a directory channel: " + name);
    }
    if (!package) {
      continue;
    }
    if (const auto added = add_package(input, *channel, *package); !added) {
      return Unexpected{added.error()};
    }
  }
  return compat::check_compatibility(input);
}

}  // namespace phm::runtime::channel
