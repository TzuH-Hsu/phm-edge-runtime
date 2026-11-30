// SPDX-License-Identifier: Apache-2.0
#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "phm/runtime/download/staging.hpp"

namespace phm::runtime::download {
namespace {

namespace fs = std::filesystem;

StagedVersion target() {
  return {.channel = "model",
          .version = {.major = 1, .minor = 2, .patch = 3},
          .artifact_id = "example"};
}

StagedVersion replacement() {
  return {.channel = "model",
          .version = {.major = 1, .minor = 2, .patch = 3},
          .artifact_id = "replacement"};
}

constexpr std::string_view kPath = "files/data/payload.bin";
constexpr std::string_view kPartial = "files/data/payload.bin.part";

class StagingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto name = (fs::canonical(fs::temp_directory_path()) / "phm-staging-XXXXXX").string();
    ASSERT_NE(::mkdtemp(name.data()), nullptr);
    root_ = name;
    ASSERT_TRUE(fs::create_directory(staging_path()));
  }

  void TearDown() override {
    std::error_code error;
    fs::remove_all(root_, error);
  }

  [[nodiscard]] fs::path staging_path() const { return root() / "staging"; }

  [[nodiscard]] const fs::path& root() const { return root_; }

 private:
  fs::path root_;
};

// GoogleTest assertions expand to control flow for each expectation.
// NOLINTBEGIN(readability-function-cognitive-complexity)
TEST_F(StagingTest, RecoversPrefixAndPublishesTheOpenCandidate) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  const auto lock = area.value().lock();
  ASSERT_TRUE(lock);
  ASSERT_TRUE(area.value().bind(target()));
  constexpr std::string_view bytes = "prefix-tail";
  {
    auto first = area.value().open_part(target(), kPath);
    ASSERT_TRUE(first);
    ASSERT_TRUE(first.value().append(std::as_bytes(std::span{bytes})));
    ASSERT_TRUE(first.value().sync());
  }
  ASSERT_TRUE(area.value().bind(target()));
  auto resumed = area.value().open_part(target(), kPath);
  ASSERT_TRUE(resumed);
  EXPECT_EQ(resumed.value().size(), bytes.size());
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX fcntl without additional arguments.
  EXPECT_EQ(::fcntl(resumed.value().fd(), F_GETFL) & O_ACCMODE, O_RDONLY);
  ASSERT_TRUE(resumed.value().truncate_to(6));
  ASSERT_TRUE(resumed.value().append(std::as_bytes(std::span{bytes.substr(7)})));
  ASSERT_TRUE(std::move(resumed.value()).complete());
  EXPECT_EQ(resumed.value().fd(), -1);
  auto final = area.value().open_complete(target(), kPath);
  ASSERT_TRUE(final);
  const auto& candidate = final.value();
  if (!candidate.has_value()) {
    FAIL() << "published file is missing";
  }
  ASSERT_EQ(candidate->size(), 10U);
  std::array<char, 10> actual{};
  ASSERT_EQ(::pread(candidate->fd(), actual.data(), actual.size(), 0), 10);
  EXPECT_EQ((std::string_view{actual.data(), actual.size()}), "prefixtail");
  EXPECT_FALSE(fs::exists(area.value().version_dir(target()) / kPartial));
}

TEST_F(StagingTest, DoesNotPublishAReplacementOfTheVerifiedPart) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  ASSERT_TRUE(area.value().bind(target()));
  auto part = area.value().open_part(target(), kPath);
  ASSERT_TRUE(part);
  const auto partial = area.value().version_dir(target()) / kPartial;
  fs::rename(partial, root() / "original");
  std::ofstream{partial} << "replacement";
  EXPECT_FALSE(std::move(part.value()).complete());
  EXPECT_FALSE(fs::exists(area.value().version_dir(target()) / kPath));
}

TEST_F(StagingTest, RejectsSymlinksAndHardlinksWithoutWritingTheirTargets) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  ASSERT_TRUE(area.value().bind(target()));
  const auto outside = root() / "outside";
  ASSERT_TRUE(fs::create_directory(outside));
  const auto redirect = area.value().files_dir(target());
  fs::create_directory_symlink(outside, redirect);

  const auto via_symlink = area.value().open_part(target(), kPath);
  ASSERT_FALSE(via_symlink);
  EXPECT_EQ(via_symlink.error().code, Errc::io_failed);
  EXPECT_TRUE(fs::is_empty(outside));

  fs::remove(redirect);
  ASSERT_TRUE(fs::create_directories(redirect / "data"));
  const auto external_file = outside / "untouched";
  std::ofstream{external_file} << "outside";
  fs::create_hard_link(external_file, area.value().version_dir(target()) / kPartial);
  const auto via_hardlink = area.value().open_part(target(), kPath);
  ASSERT_FALSE(via_hardlink);
  EXPECT_EQ(via_hardlink.error().code, Errc::io_failed);
  EXPECT_EQ(fs::file_size(external_file), 7U);
}

TEST_F(StagingTest, BootCleanupOnlyKeepsMatchingIdentity) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  ASSERT_TRUE(area.value().bind(target()));
  ASSERT_TRUE(area.value().write_metadata(target(), "resume", "prefix"));
  const auto other = root() / "other";
  ASSERT_TRUE(fs::create_directory(other));
  fs::create_directory_symlink(other, staging_path() / "unowned");
  const std::array keep{target()};
  ASSERT_TRUE(area.value().remove_all_except(keep));
  EXPECT_FALSE(fs::is_symlink(staging_path() / "unowned"));
  EXPECT_TRUE(fs::exists(other));

  auto reopen = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(reopen);
  auto resume = reopen.value().read_metadata(target(), "resume");
  ASSERT_TRUE(resume);
  EXPECT_EQ(resume.value(), "prefix");
  const std::array different{replacement()};
  ASSERT_TRUE(reopen.value().remove_all_except(different));
  EXPECT_FALSE(fs::exists(reopen.value().version_dir(target())));
}

TEST_F(StagingTest, RebindPurgesSameVersionDifferentArtifactAndRejectsStaleDiscard) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  ASSERT_TRUE(area.value().bind(target()));
  ASSERT_TRUE(area.value().write_metadata(target(), "resume", "old artifact"));
  ASSERT_TRUE(area.value().bind(replacement()));
  auto old_resume = area.value().read_metadata(replacement(), "resume");
  ASSERT_TRUE(old_resume);
  EXPECT_FALSE(old_resume.value().has_value());
  ASSERT_TRUE(area.value().remove_version(target()));
  EXPECT_TRUE(fs::exists(area.value().version_dir(replacement())));
}

TEST_F(StagingTest, ValidatesPathBeforeCreatingAnything) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  ASSERT_TRUE(area.value().bind(target()));
  for (const auto* const path : {"", "/payload", "files/../payload", "files//payload",
                                 "files/./payload", "files/payload/", ".identity"}) {
    const auto open = area.value().open_part(target(), path);
    ASSERT_FALSE(open);
    EXPECT_EQ(open.error().code, Errc::invalid_argument) << path;
  }
  EXPECT_FALSE(fs::exists(area.value().files_dir(target())));
}

TEST_F(StagingTest, RejectsSymlinkAtStagingRootAndAncestors) {
  const auto link = root() / "link";
  fs::create_directory_symlink(root(), link);
  for (const auto& path : {link, link / "staging"}) {
    const auto open = StagingArea::open(path, {});
    ASSERT_FALSE(open);
    EXPECT_EQ(open.error().code, Errc::config_invalid);
  }
}

TEST_F(StagingTest, BootCleanupUnlinksSymlinkInPlaceOfVersion) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  const auto path = area.value().version_dir(target());
  ASSERT_TRUE(fs::create_directory(path.parent_path()));
  const auto external = root() / "external";
  ASSERT_TRUE(fs::create_directory(external));
  fs::create_directory_symlink(external, path);
  const auto bind = area.value().bind(target());
  ASSERT_FALSE(bind);
  EXPECT_EQ(bind.error().code, Errc::io_failed);
  EXPECT_NE(bind.error().message.find("ELOOP"), std::string::npos);
  const std::array keep{target()};
  ASSERT_TRUE(area.value().remove_all_except(keep));
  EXPECT_FALSE(fs::is_symlink(path));
  EXPECT_TRUE(fs::is_empty(external));
}

TEST_F(StagingTest, RebindPurgesUnownedStagingBeforeOpeningPayloads) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  const auto path = area.value().version_dir(target());
  ASSERT_TRUE(fs::create_directory(path.parent_path()));
  std::ofstream{path} << "unowned";
  ASSERT_TRUE(area.value().bind(target()));
  ASSERT_TRUE(fs::is_directory(path));
  EXPECT_FALSE(fs::exists(path / "manifest.json"));
}

TEST_F(StagingTest, AbsentEntriesCanBeRemovedBeforeAndAfterStaging) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  const auto version = target();
  ASSERT_TRUE(area.value().remove_version(version));
  ASSERT_TRUE(area.value().bind(version));
  ASSERT_TRUE(area.value().remove_metadata(version, "resume"));
  ASSERT_TRUE(area.value().remove_part(version, kPath));
  ASSERT_TRUE(area.value().remove_file(version, kPath));

  const auto missing = area.value().is_complete(version, kPath);
  ASSERT_TRUE(missing);
  EXPECT_FALSE(missing.value());
  auto part = area.value().open_part(version, kPath);
  ASSERT_TRUE(part);
  EXPECT_FALSE(part.value().truncate_to(1));
  ASSERT_TRUE(part.value().truncate_to_zero());
  ASSERT_TRUE(area.value().remove_part(version, kPath));

  ASSERT_TRUE(area.value().write_metadata(version, "resume", "report"));
  ASSERT_TRUE(area.value().remove_metadata(version, "resume"));
  const auto deleted = area.value().read_metadata(version, "resume");
  ASSERT_TRUE(deleted);
  EXPECT_FALSE(deleted.value());
  ASSERT_TRUE(area.value().remove_version(version));
  ASSERT_TRUE(area.value().remove_version(version));
}

TEST_F(StagingTest, ValidatesConfigurationAndExpectedOwnership) {
  EXPECT_FALSE(StagingArea::open("", {}));
  EXPECT_FALSE(StagingArea::open(staging_path() / ".." / "staging", {}));
  const std::array roots{root() / "absent"};
  EXPECT_FALSE(StagingArea::open(staging_path(), roots));
  const std::array same_disk{root()};
  auto area = StagingArea::open(staging_path(), same_disk);
  ASSERT_TRUE(area);

  const StagedVersion bad_channel{.channel = "../outside", .version = {}, .artifact_id = "payload"};
  EXPECT_FALSE(area.value().bind(bad_channel));
  EXPECT_FALSE(area.value().remove_version(bad_channel));
  const std::array invalid_keep{bad_channel};
  EXPECT_FALSE(area.value().remove_all_except(invalid_keep));
  const auto version = target();
  EXPECT_FALSE(area.value().open_part(version, kPath));
  ASSERT_TRUE(area.value().bind(version));
  EXPECT_FALSE(area.value().open_part(replacement(), kPath));

  EXPECT_FALSE(area.value().read_metadata(version, "../escape"));
  EXPECT_FALSE(area.value().write_metadata(version, ".tmp", "invalid"));
  EXPECT_FALSE(area.value().remove_metadata(version, "."));
}

TEST_F(StagingTest, RefusesStagingThatCouldDeleteAnInstalledChannel) {
  EXPECT_FALSE(StagingArea::open("/", {}));

  const auto installed = staging_path() / "installed";
  ASSERT_TRUE(fs::create_directory(installed));
  const std::array at_staging{staging_path()};
  const std::array inside_staging{installed};
  EXPECT_FALSE(StagingArea::open(staging_path(), at_staging));
  EXPECT_FALSE(StagingArea::open(staging_path(), inside_staging));

  const auto alias = root() / "installed-alias";
  fs::create_directory_symlink(installed, alias);
  const std::array alias_into_staging{alias};
  EXPECT_FALSE(StagingArea::open(staging_path(), alias_into_staging));

  const std::array above_staging{root()};
  EXPECT_TRUE(StagingArea::open(staging_path(), above_staging));
  const auto sibling = root() / "sibling";
  ASSERT_TRUE(fs::create_directory(sibling));
  const std::array beside_staging{sibling};
  EXPECT_TRUE(StagingArea::open(staging_path(), beside_staging));
}

TEST_F(StagingTest, RejectsSymlinkAtFinalNameAndCanCleanIt) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  const auto version = target();
  ASSERT_TRUE(area.value().bind(version));
  const auto outside = root() / "outside";
  std::ofstream{outside} << "untouched";
  const auto final = area.value().bundle_path(version);
  fs::create_symlink(outside, final);
  EXPECT_FALSE(area.value().open_part(version, "bundle.raucb"));
  EXPECT_FALSE(area.value().open_complete(version, "bundle.raucb"));
  ASSERT_TRUE(area.value().remove_file(version, "bundle.raucb"));
  EXPECT_FALSE(fs::is_symlink(final));
  EXPECT_EQ(fs::file_size(outside), 9U);
}

TEST_F(StagingTest, PurgesExtraneousPayloadsAndSymlinksBeforeHandoff) {
  auto area = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(area);
  const auto version = target();
  ASSERT_TRUE(area.value().bind(version));
  auto part = area.value().open_part(version, kPath);
  ASSERT_TRUE(part);
  ASSERT_TRUE(std::move(part).value().complete());
  const auto files = area.value().files_dir(version);
  const auto outside = root() / "outside";
  ASSERT_TRUE(fs::create_directory(outside));
  std::ofstream{outside / "retain.bin"} << "retained";
  fs::create_directory_symlink(outside, files / "outside-link");
  ASSERT_TRUE(fs::create_directories(files / "other" / "deep"));
  std::ofstream{files / "other" / "deep" / "unlisted.bin"} << "extra";
  std::ofstream{files / "data" / "unlisted.part"} << "stray";

  const std::array<std::string, 1> signed_paths{"data/payload.bin"};
  ASSERT_TRUE(area.value().retain_payloads(version, signed_paths));
  EXPECT_TRUE(fs::is_regular_file(area.value().version_dir(version) / kPath));
  EXPECT_FALSE(fs::is_symlink(files / "outside-link"));
  EXPECT_FALSE(fs::exists(files / "other"));
  EXPECT_FALSE(fs::exists(files / "data" / "unlisted.part"));
  EXPECT_EQ(fs::file_size(outside / "retain.bin"), 8U);

  const std::array<std::string, 2> file_and_directory{"data", "data/payload.bin"};
  EXPECT_FALSE(area.value().retain_payloads(version, file_and_directory));
  ASSERT_TRUE(area.value().retain_payloads(version, {}));
  EXPECT_TRUE(fs::is_empty(files));

  const std::array<std::string, 1> missing{"absent"};
  EXPECT_FALSE(area.value().retain_payloads(version, missing));
}

TEST_F(StagingTest, LocksAcrossStagingAreaInstances) {
  auto first = StagingArea::open(staging_path(), {});
  auto second = StagingArea::open(staging_path(), {});
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  {
    const auto lock = first.value().lock();
    ASSERT_TRUE(lock);
    const auto busy = second.value().lock();
    ASSERT_FALSE(busy);
    EXPECT_EQ(busy.error().code, Errc::busy);
  }
  EXPECT_TRUE(second.value().lock());
}

// NOLINTEND(readability-function-cognitive-complexity)

}  // namespace
}  // namespace phm::runtime::download
