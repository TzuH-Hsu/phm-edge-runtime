// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/compat/compatibility.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace phm::runtime::compat {
namespace {

constexpr Version kImage{.major = 4};

ApplicationDeclaration example_app() {
  return {.channel = "app",
          .version = {.major = 1, .minor = 4},
          .runtime_contract_min = 2,
          .runtime_contract_max = 3,
          .feature_set_versions = {3, 4},
          .min_os_version = kImage};
}

ModelDeclaration example_model() {
  return {.channel = "model",
          .version = {.major = 2, .minor = 2},
          .runtime_contract = 3,
          .feature_set_version = 4};
}

TEST(Compatibility, AcceptsInclusiveContractBounds) {
  EXPECT_EQ(
      check_compatibility({kImage, example_app(), {example_model(), {"other", {1, 0, 0}, 2, 3}}}),
      CompatibilityReport{});
}

TEST(Compatibility, ReportsEveryFailureInInputAndRuleOrder) {
  const ApplicationDeclaration app{.channel = "app",
                                   .version = {.major = 1, .minor = 4, .patch = 0},
                                   .runtime_contract_min = 2,
                                   .runtime_contract_max = 3,
                                   .feature_set_versions = {3, 4},
                                   .min_os_version = {.major = 4, .minor = 1, .patch = 0}};
  const auto report =
      check_compatibility({.image_version = kImage,
                           .application = app,
                           .models = {{.channel = "model-z",
                                       .version = {.major = 1, .minor = 0, .patch = 0},
                                       .runtime_contract = 5,
                                       .feature_set_version = 7},
                                      {.channel = "model-a",
                                       .version = {.major = 1, .minor = 0, .patch = 0},
                                       .runtime_contract = 1,
                                       .feature_set_version = 3}}});
  EXPECT_FALSE(report.compatible);
  EXPECT_EQ(report.failures,
            (std::vector<FailedField>{{Field::runtime_contract, "model-z", "2..3", "5"},
                                      {Field::feature_set_version, "model-z", "[3, 4]", "7"},
                                      {Field::runtime_contract, "model-a", "2..3", "1"},
                                      {Field::min_os_version, "app", "4.0.0", "4.1.0"}}));
  EXPECT_EQ(to_string(Field::runtime_contract), "runtime_contract");
  EXPECT_EQ(to_string(Field::feature_set_version), "feature_set_version");
  EXPECT_EQ(to_string(Field::min_os_version), "min_os_version");
}

TEST(Compatibility, ChecksImageNumericallyEvenWithoutModels) {
  const ApplicationDeclaration app{.channel = "app",
                                   .version = {.major = 1, .minor = 4, .patch = 0},
                                   .runtime_contract_min = 2,
                                   .runtime_contract_max = 3,
                                   .feature_set_versions = {3, 4},
                                   .min_os_version = {.major = 1, .minor = 10, .patch = 0}};
  EXPECT_FALSE(check_compatibility({{1, 9, 0}, app, {}}).compatible);
  EXPECT_TRUE(check_compatibility({{1, 10, 0}, app, {}}).compatible);
  EXPECT_TRUE(check_compatibility({{1, 11, 0}, app, {}}).compatible);
}

TEST(Compatibility, NoApplicationIsCompatibleAndAnInvertedRangeAcceptsNothing) {
  EXPECT_EQ(check_compatibility({kImage, {}, {example_model()}}), CompatibilityReport{});
  const ApplicationDeclaration app{.channel = "app",
                                   .version = {.major = 1, .minor = 4, .patch = 0},
                                   .runtime_contract_min = 3,
                                   .runtime_contract_max = 2,
                                   .feature_set_versions = {3, 4},
                                   .min_os_version = kImage};
  EXPECT_EQ(check_compatibility({kImage, app, {example_model()}}).failures,
            (std::vector<FailedField>{{Field::runtime_contract, "model", "3..2", "3"}}));
}

TEST(Compatibility, OverlaysCandidatesAndPreservesOtherModelsAndOriginalInput) {
  const ModelDeclaration old{.channel = "model",
                             .version = {.major = 2, .minor = 1, .patch = 0},
                             .runtime_contract = 2,
                             .feature_set_version = 3};
  const ModelDeclaration other{.channel = "other",
                               .version = {.major = 1, .minor = 0, .patch = 0},
                               .runtime_contract = 2,
                               .feature_set_version = 3};
  const ApplicationDeclaration app{.channel = "app",
                                   .version = {.major = 1, .minor = 3, .patch = 0},
                                   .runtime_contract_min = 1,
                                   .runtime_contract_max = 2,
                                   .feature_set_versions = {3},
                                   .min_os_version = kImage};
  const CompatibilityInput active{
      .image_version = kImage, .application = app, .models = {old, other}};

  const auto model_candidate = with_model(active, example_model());
  EXPECT_EQ(model_candidate.models, (std::vector<ModelDeclaration>{example_model(), other}));
  EXPECT_EQ(check_compatibility(model_candidate).failures,
            (std::vector<FailedField>{{Field::runtime_contract, "model", "1..2", "3"},
                                      {Field::feature_set_version, "model", "[3]", "4"}}));
  const auto app_candidate = with_application(model_candidate, example_app());
  EXPECT_EQ(app_candidate.application, example_app());
  EXPECT_TRUE(check_compatibility(app_candidate).compatible);
  EXPECT_EQ(with_model({kImage, example_app(), {other}}, example_model()).models,
            (std::vector<ModelDeclaration>{other, example_model()}));
  EXPECT_EQ(active, (CompatibilityInput{kImage, app, {old, other}}));
}

TEST(Compatibility, RejectsApplicationCandidateRequiringANewerImage) {
  const CompatibilityInput active{
      .image_version = kImage, .application = example_app(), .models = {example_model()}};
  const ApplicationDeclaration candidate{.channel = "app",
                                         .version = {.major = 1, .minor = 5, .patch = 0},
                                         .runtime_contract_min = 2,
                                         .runtime_contract_max = 3,
                                         .feature_set_versions = {3, 4},
                                         .min_os_version = {.major = 4, .minor = 1, .patch = 0}};
  const auto report = check_compatibility(with_application(active, candidate));
  EXPECT_FALSE(report.compatible);
  EXPECT_EQ(report.failures,
            (std::vector<FailedField>{{Field::min_os_version, "app", "4.0.0", "4.1.0"}}));
  EXPECT_EQ(active.application, example_app());
  EXPECT_TRUE(check_compatibility(active).compatible);
}

}  // namespace
}  // namespace phm::runtime::compat
