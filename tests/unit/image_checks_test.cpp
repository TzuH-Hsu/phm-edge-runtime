// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/channel/image_checks.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace phm::runtime::channel {
namespace {

namespace fs = std::filesystem;

constexpr Version kCurrent{.major = 4, .minor = 0, .patch = 0};
constexpr Version kTarget{.major = 4, .minor = 1, .patch = 0};

class FakeRauc final : public RaucClient {
 public:
  explicit FakeRauc(Expected<std::optional<verify::BundleManifest>> answer)
      : answer_{std::move(answer)} {}

  Expected<std::optional<verify::BundleManifest>> info(const fs::path& bundle) override {
    calls_.push_back("info " + bundle.string());
    return answer_;
  }
  Expected<Done> install(const fs::path& /*bundle*/) override { return change("install"); }
  Expected<RaucSlotStatus> status() override {
    calls_.emplace_back("status");
    return RaucSlotStatus{};
  }
  Expected<Done> mark_booted_good() override { return change("mark-good"); }
  Expected<Done> mark_active(std::string_view /*slot_name*/) override {
    return change("mark-active");
  }
  [[nodiscard]] const std::vector<std::string>& calls() const { return calls_; }

 private:
  Expected<Done> change(std::string call) {
    calls_.push_back(std::move(call));
    return Done{};
  }

  Expected<std::optional<verify::BundleManifest>> answer_;
  std::vector<std::string> calls_;
};

// RAUC checks the signature of a bundle, so this check must not run.
class UnusedSignatureCheck final : public verify::SignatureCheck {
 public:
  [[nodiscard]] verify::VerifyResult verify(
      std::span<const std::byte> /*content*/,
      std::span<const std::byte> /*signature_der*/) const override {
    ADD_FAILURE() << "the manifest signature check ran";
    return Unexpected{verify::SignatureRejection{}};
  }
};

verify::BundleManifest manifest() {
  return {.compatible = "example-image", .version = "4.1.0", .min_upgrade_from = "4.0.0"};
}

Expected<ImageBundleCheck> check(FakeRauc& rauc, bool is_blocklisted = false) {
  const UnusedSignatureCheck signatures;
  const verify::ManifestChecker checker{signatures, "example-image"};
  verify::CheckContext context;
  context.channel = "image";
  context.kind = ChannelKind::image;
  context.artifact_id = "art-0061";
  context.target_version = kTarget;
  context.current = kCurrent;
  context.floor = kCurrent;
  context.is_blocklisted = [=](const Version& /*version*/) { return is_blocklisted; };
  return check_image_bundle(rauc, checker, "/staging/bundle.raucb", context);
}

TEST(ImageBundleCheck, PassesAValidBundleAndChangesNoSlot) {
  FakeRauc rauc{std::optional{manifest()}};
  const auto checked = check(rauc);
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_EQ(checked.value().outcome, verify::CheckOutcome::pass());
  EXPECT_EQ(checked.value().manifest, manifest());
  EXPECT_EQ(rauc.calls(), (std::vector<std::string>{"info /staging/bundle.raucb"}));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(ImageBundleCheck, RejectsABundleBeforeAnySlotChanges) {
  auto other_device = manifest();
  other_device.compatible = "other-image";
  auto bad_version = manifest();
  bad_version.version = "latest";
  auto no_version = manifest();
  no_version.version = "";
  auto too_far = manifest();
  too_far.min_upgrade_from = "4.0.5";
  const std::vector<std::pair<std::optional<verify::BundleManifest>, ResultCode>> cases{
      {std::nullopt, ResultCode::rejected_signature}, {other_device, ResultCode::rejected_channel},
      {bad_version, ResultCode::rejected_manifest},   {no_version, ResultCode::rejected_manifest},
      {too_far, ResultCode::rejected_upgrade_path},
  };
  for (const auto& [bundle, code] : cases) {
    SCOPED_TRACE(to_string(code));
    FakeRauc rauc{bundle};
    const auto checked = check(rauc);
    ASSERT_TRUE(checked) << checked.error().message;
    EXPECT_EQ(checked.value().outcome.code, code);
    EXPECT_EQ(rauc.calls().size(), 1U);
  }
  FakeRauc rauc{std::optional{manifest()}};
  const auto blocked = check(rauc, true);
  ASSERT_TRUE(blocked);
  EXPECT_EQ(blocked.value().outcome.code, ResultCode::rejected_blacklisted);
}

TEST(ImageBundleCheck, AFaultOfRaucIsNoRejection) {
  FakeRauc rauc{make_error(Errc::external_command_failed, "rauc: killed")};
  const auto checked = check(rauc);
  ASSERT_FALSE(checked);
  EXPECT_EQ(checked.error().code, Errc::external_command_failed);
}

class ImageVersionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (fs::temp_directory_path() / "image-version-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
  }
  void TearDown() override {
    std::error_code error;
    fs::remove_all(directory_, error);
    EXPECT_FALSE(error);
  }
  [[nodiscard]] Expected<Version> read(const std::string& content) const {
    std::ofstream{directory_ / "os-release"} << content;
    return read_image_version(directory_ / "os-release");
  }
  [[nodiscard]] const fs::path& directory() const { return directory_; }

 private:
  fs::path directory_;
};

TEST_F(ImageVersionTest, ReadsTheVersionWithAndWithoutQuotes) {
  for (const auto* const content :
       {"ID=example\nIMAGE_VERSION=\"4.1.0\"\n", "IMAGE_VERSION=4.1.0", "IMAGE_VERSION='4.1.0'\n",
        "IMAGE_VERSION=1.0.0\nIMAGE_VERSION=4.1.0\n"}) {
    SCOPED_TRACE(content);
    const auto version = read(content);
    ASSERT_TRUE(version) << version.error().message;
    EXPECT_EQ(version.value(), kTarget);
  }
}

TEST_F(ImageVersionTest, RefusesAMissingOrInvalidVersion) {
  for (const auto* const content : {"", "VERSION=4.1.0\n", "#IMAGE_VERSION=4.1.0\n",
                                    "IMAGE_VERSION=latest\n", "IMAGE_VERSION=\"4.1.0\n"}) {
    SCOPED_TRACE(content);
    const auto version = read(content);
    ASSERT_FALSE(version);
    EXPECT_EQ(version.error().code, Errc::parse_failed);
  }
  const auto missing = read_image_version(directory() / "missing");
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, Errc::io_failed);
}

}  // namespace
}  // namespace phm::runtime::channel
