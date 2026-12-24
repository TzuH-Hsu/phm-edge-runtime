// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

#include "phm/runtime/compat/compatibility.hpp"
#include "phm/runtime/verify/manifest.hpp"

namespace phm::runtime::compat {
namespace {

namespace fs = std::filesystem;
constexpr Version kImage{.major = 4};
constexpr std::string_view kFixtures = PHM_RUNTIME_FIXTURE_DIR "/compat";

class CompatibilityDisk : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (fs::temp_directory_path() / "compatibility-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    root_ = pattern;
    install("stable", "example-app-1.4.0", "app-1.4.0.manifest.json");
    install("detector", "example-model-2.2.0", "model-2.2.0.manifest.json");
  }

  void TearDown() override {
    if (!root_.empty()) {
      std::error_code error;
      fs::remove_all(root_, error);
      EXPECT_FALSE(error);
    }
  }

  void install(std::string_view name, std::string_view package, std::string_view fixture) const {
    const auto target = fs::path{"versions"} / package;
    const auto directory = root_ / name / target;
    fs::create_directories(directory);
    fs::copy_file(fs::path{kFixtures} / fixture, directory / "manifest.json");
    fs::create_symlink(target, root_ / name / "current");
  }

  [[nodiscard]] auto channels() const {
    return std::array{
        config::ChannelSettings{.name = "image", .kind = ChannelKind::image, .root_dir = {}},
        config::ChannelSettings{
            .name = "stable", .kind = ChannelKind::application, .root_dir = root_ / "stable"},
        config::ChannelSettings{
            .name = "detector", .kind = ChannelKind::model, .root_dir = root_ / "detector"}};
  }

  void expect_error(Errc code, const fs::path& path, std::string_view channel = "stable") const {
    const auto result = read_active_input(channels(), kImage);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, code);
    EXPECT_NE(result.error().message.find(channel), std::string::npos);
    EXPECT_NE(result.error().message.find(path.string()), std::string::npos);
  }

  [[nodiscard]] const fs::path& root() const { return root_; }

 private:
  fs::path root_;
};

TEST_F(CompatibilityDisk, ReadsTypedDeclarationsFromInstalledVersions) {
  const auto input = read_active_input(channels(), kImage);
  ASSERT_TRUE(input);
  EXPECT_EQ(input.value(),
            (CompatibilityInput{kImage,
                                ApplicationDeclaration{"stable", {1, 4, 0}, 2, 3, {3, 4}, kImage},
                                {{"detector", {2, 2, 0}, 3, 4}}}));
  EXPECT_TRUE(check_compatibility(input.value()).compatible);
}

TEST_F(CompatibilityDisk, FollowsCurrentBetweenPackagesWithTheSameVersion) {
  const auto current = root() / "detector/current";
  const fs::path other{"versions/other-model-2.2.0"};
  fs::create_directory(root() / "detector" / other);
  constexpr std::string_view manifest =
      R"({"schema_version":1,"channel":"model","runtime_contract":7,"model":{"model_id":"other-model","version":"2.2.0","path":"model.bin","sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},"input":{"feature_contract":{"feature_set_version":4}}})";
  std::ofstream{root() / "detector" / other / "manifest.json"} << manifest;
  fs::remove(current);
  fs::create_symlink(other, current);
  const auto input = read_active_input(channels(), kImage);
  ASSERT_TRUE(input) << input.error().message;
  ASSERT_EQ(input.value().models.size(), 1U);
  EXPECT_EQ(input.value().models.front().runtime_contract, 7U);
}

TEST_F(CompatibilityDisk, OnlyMissingCurrentMakesAChannelAbsent) {
  const auto current = root() / "detector/current";
  fs::remove(current);
  const auto input = read_active_input(channels(), kImage);
  ASSERT_TRUE(input);
  EXPECT_TRUE(input.value().models.empty());
  EXPECT_TRUE(check_compatibility(input.value()).compatible);

  std::ofstream{current} << "versions/example-model-2.2.0";
  expect_error(Errc::parse_failed, current, "detector");
}

TEST_F(CompatibilityDisk, RequiresExactRelativeVersionTarget) {
  const auto current = root() / "stable/current";
  for (const auto* invalid :
       {"versions/latest", "versions/1.4.0", "versions//example-app-1.4.0",
        "versions/example-app-1.4.0/", "./versions/example-app-1.4.0",
        "../stable/versions/example-app-1.4.0", "/versions/example-app-1.4.0"}) {
    SCOPED_TRACE(invalid);
    fs::remove(current);
    fs::create_symlink(invalid, current);
    expect_error(Errc::parse_failed, current);
  }
}

TEST_F(CompatibilityDisk, ReportsMissingManifestAndDanglingVersion) {
  const auto version = root() / "stable/versions/example-app-1.4.0";
  fs::remove(version / "manifest.json");
  expect_error(Errc::not_found, version / "manifest.json");
  fs::remove(version);
  expect_error(Errc::not_found, version);
}

TEST_F(CompatibilityDisk, RejectsSymlinksBelowTheConfiguredRoot) {
  const auto manifest = root() / "stable/versions/example-app-1.4.0/manifest.json";
  fs::remove(manifest);
  fs::create_symlink(fs::path{kFixtures} / "app-1.4.0.manifest.json", manifest);
  expect_error(Errc::io_failed, manifest);
  const auto version = manifest.parent_path();
  fs::rename(version, root() / "redirected-version");
  fs::create_directory_symlink(root() / "redirected-version", version);
  expect_error(Errc::io_failed, version);
  const auto versions = version.parent_path();
  fs::rename(versions, root() / "redirected-versions");
  fs::create_directory_symlink(root() / "redirected-versions", versions);
  expect_error(Errc::io_failed, versions);
}

TEST_F(CompatibilityDisk, RejectsNonRegularManifest) {
  const auto manifest = root() / "stable/versions/example-app-1.4.0/manifest.json";
  fs::remove(manifest);
  fs::create_directory(manifest);
  expect_error(Errc::io_failed, manifest);
}

TEST_F(CompatibilityDisk, ChecksSignedKindLayerNameAndVersion) {
  const auto manifest = root() / "stable/versions/example-app-1.4.0/manifest.json";
  for (
      const auto* invalid : {
          "{",
          R"({"channel":"model","name":"example-app","version":"1.4.0","runtime_contract":{"min":2,"max":3},"feature_set_version":[3],"min_os_version":"4.0.0","files":[{"path":"file","sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","size":0}]})",
          R"({"channel":"app","name":"example-app","version":"1.4.1","runtime_contract":{"min":2,"max":3},"feature_set_version":[3],"min_os_version":"4.0.0","files":[{"path":"file","sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","size":0}]})",
          R"({"channel":"app","name":"other-app","version":"1.4.0","runtime_contract":{"min":2,"max":3},"feature_set_version":[3],"min_os_version":"4.0.0","files":[{"path":"file","sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","size":0}]})",
      }) {
    SCOPED_TRACE(invalid);
    std::ofstream{manifest} << invalid;
    expect_error(Errc::parse_failed, manifest);
  }
}

TEST_F(CompatibilityDisk, PreservesUnsupportedSchemaError) {
  const auto manifest = root() / "detector/versions/example-model-2.2.0/manifest.json";
  std::ofstream{manifest} << R"({"schema_version":2,"channel":"model"})";
  expect_error(Errc::unsupported_format, manifest, "detector");
}

TEST_F(CompatibilityDisk, RejectsDuplicateApplicationChannelsEvenIfAbsent) {
  fs::remove(root() / "stable/current");
  const auto configured = std::array{
      config::ChannelSettings{
          .name = "stable", .kind = ChannelKind::application, .root_dir = root() / "stable"},
      config::ChannelSettings{
          .name = "second", .kind = ChannelKind::application, .root_dir = root() / "second"}};
  const auto result = read_active_input(configured, kImage);
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Errc::invalid_argument);
  EXPECT_NE(result.error().message.find("second"), std::string::npos);
  EXPECT_NE(result.error().message.find((root() / "second").string()), std::string::npos);
}

TEST_F(CompatibilityDisk, ReplacementCanExcludeAnUnreadableSupersededDeclaration) {
  const auto configured = channels();
  const auto original = read_active_input(configured, kImage);
  ASSERT_TRUE(original);
  const auto& candidate = original.value().application;
  if (!candidate) {
    FAIL() << "missing application declaration";
  }
  const auto manifest = root() / "stable/versions/example-app-1.4.0/manifest.json";
  std::ofstream{manifest} << "{";
  expect_error(Errc::parse_failed, manifest);

  const std::array others{configured.front(), configured.back()};
  const auto input = read_active_input(others, kImage);
  ASSERT_TRUE(input);
  EXPECT_EQ(check_compatibility(with_application(input.value(), *candidate)),
            CompatibilityReport{});
  EXPECT_EQ(fs::read_symlink(root() / "stable/current"), fs::path{"versions/example-app-1.4.0"});
}

TEST(CompatibilityDeclaration, WrongTypedFieldsAreInvalidArguments) {
  const verify::Manifest app{.channel = "app",
                             .name = {},
                             .version = {},
                             .files = {},
                             .min_upgrade_from = {},
                             .fields = verify::ApplicationFields{}};
  const verify::Manifest model{.channel = "model",
                               .name = {},
                               .version = {},
                               .files = {},
                               .min_upgrade_from = {},
                               .fields = verify::ModelFields{}};
  const auto bad_app = application_declaration("stable", model);
  const auto bad_model = model_declaration("detector", app);
  ASSERT_FALSE(bad_app);
  ASSERT_FALSE(bad_model);
  EXPECT_EQ(bad_app.error().code, Errc::invalid_argument);
  EXPECT_EQ(bad_model.error().code, Errc::invalid_argument);
}

}  // namespace
}  // namespace phm::runtime::compat
