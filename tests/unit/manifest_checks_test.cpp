// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/verify/manifest_checks.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <string_view>

#include "support/fake_signature_check.hpp"

namespace phm::runtime::verify {
namespace {

using Json = nlohmann::json;
using test::FakeSignatureCheck;

CheckOutcome check(const ManifestChecker& checker, const Json& manifest,
                   const CheckContext& context) {
  const std::string bytes = manifest.dump();
  const auto result = checker.check_before_download(std::as_bytes(std::span(bytes)), {}, context);
  EXPECT_TRUE(result);
  return result ? result.value().outcome : CheckOutcome{};
}

Json fixture(std::string_view name) {
  std::ifstream file(std::filesystem::path(PHM_RUNTIME_FIXTURE_DIR) / "manifest" / name);
  return Json::parse(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

CheckContext application(const std::filesystem::path& directory) {
  return {.channel = "stable",
          .kind = ChannelKind::application,
          .artifact_id = "example-id",
          .target_name = "example-app",
          .target_version = {.major = 1, .minor = 4, .patch = 0},
          .current = Version{.major = 1, .minor = 3, .patch = 0},
          .current_name = "example-app",
          .floor = Version{.major = 1, .minor = 3, .patch = 0},
          .is_blocklisted =
              [](const Version& version) {
                return version == Version{.major = 1, .minor = 3, .patch = 5};
              },
          .files_dir = directory};
}

CheckContext model(const std::filesystem::path& directory) {
  return {.channel = "production",
          .kind = ChannelKind::model,
          .artifact_id = "example-model-id",
          .target_name = "example-model",
          .target_version = {.major = 2, .minor = 2, .patch = 0},
          .current = Version{.major = 2, .minor = 1, .patch = 0},
          .current_name = "example-model",
          .floor = Version{.major = 2, .minor = 1, .patch = 0},
          .is_blocklisted = [](const Version&) { return false; },
          .files_dir = directory};
}

class ManifestChecksTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (std::filesystem::temp_directory_path() / "manifest-checks-XXXXXX").string();
    // mkdtemp writes in place and the string already has room for the terminator.
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    root = pattern;
    files = root / "files";
    std::filesystem::create_directory(files);
  }

  void TearDown() override {
    if (!root.empty()) {
      std::error_code error;
      std::filesystem::remove_all(root, error);
      EXPECT_FALSE(error);
    }
  }

  void stage(std::string_view path, std::string_view content) const {
    const auto destination = files / path;
    std::filesystem::create_directories(destination.parent_path());
    std::ofstream out(destination, std::ios::binary);
    out << content;
    out.close();
    ASSERT_TRUE(out);
  }

  // TEST_F bodies use the fixture's shared temporary paths and checkers.
  // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
  const FakeSignatureCheck app_signature{
      SignerInfo{.channel = "phm-release-app", .subject = {}, .issuer = {}, .serial_hex = {}}};
  const FakeSignatureCheck model_signature{
      SignerInfo{.channel = "phm-release-model", .subject = {}, .issuer = {}, .serial_hex = {}}};
  const ManifestChecker app_checker{app_signature, "example-compatible"};
  const ManifestChecker model_checker{model_signature, "example-compatible"};
  std::filesystem::path root;
  std::filesystem::path files;
  // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
};

TEST_F(ManifestChecksTest, ConfiguredNamesAreIndependentOfTheSignedLayer) {
  EXPECT_EQ(check(app_checker, fixture("application-valid.json"), application(files)).status,
            CheckStatus::passed);
  EXPECT_EQ(check(model_checker, fixture("model-valid.json"), model(files)).status,
            CheckStatus::passed);
}

TEST_F(ManifestChecksTest, EachLayerOrSignerMismatchRejects) {
  auto manifest = fixture("application-valid.json");
  manifest.at("channel") = "model";
  EXPECT_EQ(check(app_checker, manifest, application(files)).code, ResultCode::rejected_channel);

  const auto app = fixture("application-valid.json");
  EXPECT_EQ(check(model_checker, app, application(files)).code, ResultCode::rejected_channel);
  EXPECT_EQ(check(model_checker, fixture("model-valid.json"), application(files)).code,
            ResultCode::rejected_channel);

  const FakeSignatureCheck unknown{
      SignerInfo{.channel = "model", .subject = {}, .issuer = {}, .serial_hex = {}}};
  EXPECT_EQ(check(ManifestChecker{unknown, ""}, fixture("model-valid.json"), model(files)).code,
            ResultCode::rejected_channel);
}

TEST_F(ManifestChecksTest, SignaturePrecedesLayerAndLayerPrecedesPayloadParsing) {
  const FakeSignatureCheck failing{Unexpected<SignatureRejection>{
      {.reason = SignatureFailure::bad_signature, .message = "test rejection"}}};
  const ManifestChecker checker{failing, ""};
  const std::string_view invalid = "invalid JSON";
  const auto rejected =
      checker.check_before_download(std::as_bytes(std::span(invalid)), {}, application(files));
  ASSERT_TRUE(rejected);
  EXPECT_EQ(rejected.value().outcome.code, ResultCode::rejected_signature);
  EXPECT_FALSE(rejected.value().signer);
  const auto invalid_manifest =
      app_checker.check_before_download(std::as_bytes(std::span(invalid)), {}, application(files));
  ASSERT_TRUE(invalid_manifest);
  EXPECT_EQ(invalid_manifest.value().outcome.code, ResultCode::rejected_manifest);
  EXPECT_TRUE(invalid_manifest.value().signer);
  EXPECT_FALSE(invalid_manifest.value().manifest);

  EXPECT_EQ(check(app_checker, Json{{"channel", "model"}}, application(files)).code,
            ResultCode::rejected_channel);
  EXPECT_EQ(check(app_checker, Json{{"channel", ""}}, application(files)).code,
            ResultCode::rejected_manifest);
  EXPECT_EQ(check(app_checker, Json{{"channel", 1}}, application(files)).code,
            ResultCode::rejected_manifest);
  EXPECT_EQ(check(app_checker, Json::object(), application(files)).code,
            ResultCode::rejected_manifest);
}

class ExactBytesSignature final : public SignatureCheck {
 public:
  [[nodiscard]] VerifyResult verify(std::span<const std::byte> content,
                                    std::span<const std::byte> signature) const override {
    constexpr std::string_view manifest = "{  \"channel\" : \"model\", \"schema_version\" : 2 }\n";
    constexpr std::string_view detached = "detached-signature";
    EXPECT_TRUE(std::ranges::equal(content, std::as_bytes(std::span(manifest))));
    EXPECT_TRUE(std::ranges::equal(signature, std::as_bytes(std::span(detached))));
    return SignerInfo{
        .channel = "phm-release-model", .subject = {}, .issuer = {}, .serial_hex = {}};
  }
};

TEST_F(ManifestChecksTest, VerifiesTheOriginalManifestAndSignatureBytes) {
  const ExactBytesSignature signatures;
  const ManifestChecker checker{signatures, ""};
  constexpr std::string_view manifest = "{  \"channel\" : \"model\", \"schema_version\" : 2 }\n";
  constexpr std::string_view detached = "detached-signature";
  const auto result = checker.check_before_download(
      std::as_bytes(std::span(manifest)), std::as_bytes(std::span(detached)), model(files));
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().outcome.code, ResultCode::rejected_incompatible);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ManifestChecksTest, EachVersionPolicyReturnsItsOwnResult) {
  struct Case {
    const char* version = nullptr;
    Version target{};
    ResultCode code{};
  };
  constexpr std::array cases{
      Case{.version = "1.4.0",
           .target = {.major = 1, .minor = 4, .patch = 1},
           .code = ResultCode::rejected_manifest},
      Case{.version = "1.2.9",
           .target = {.major = 1, .minor = 2, .patch = 9},
           .code = ResultCode::rejected_downgrade},
      Case{.version = "1.3.5",
           .target = {.major = 1, .minor = 3, .patch = 5},
           .code = ResultCode::rejected_blacklisted},
  };
  for (const auto& entry : cases) {
    SCOPED_TRACE(entry.version);
    auto manifest = fixture("application-valid.json");
    manifest.at("version") = entry.version;
    auto context = application(files);
    context.target_version = entry.target;
    EXPECT_EQ(check(app_checker, manifest, context).code, entry.code);
  }

  auto manifest = fixture("application-valid.json");
  auto context = application(files);
  manifest.at("min_upgrade_from") = "1.3.1";
  EXPECT_EQ(check(app_checker, manifest, context).code, ResultCode::rejected_upgrade_path);
  manifest.at("min_upgrade_from") = "1.3.0";
  EXPECT_EQ(check(app_checker, manifest, context).status, CheckStatus::passed);

  context.current = Version{.major = 1, .minor = 4, .patch = 0};
  context.floor = Version{.major = 2, .minor = 0, .patch = 0};
  context.is_blocklisted = [](const Version&) {
    ADD_FAILURE() << "An unchanged target must not consult the blocklist";
    return true;
  };
  const auto no_action = check(app_checker, manifest, context);
  EXPECT_EQ(no_action.status, CheckStatus::no_action);
  EXPECT_FALSE(no_action.code);
  EXPECT_FALSE(no_action.is_final());
}

TEST_F(ManifestChecksTest, SignedNameMustEqualTheTargetName) {
  auto context = model(files);
  context.target_name = "other-model";
  EXPECT_EQ(check(model_checker, fixture("model-valid.json"), context).code,
            ResultCode::rejected_manifest);
  auto app = application(files);
  app.target_name = "other-app";
  EXPECT_EQ(check(app_checker, fixture("application-valid.json"), app).code,
            ResultCode::rejected_manifest);
}

TEST_F(ManifestChecksTest, OnlyTheSameArtifactIsNoAction) {
  auto context = model(files);
  context.current = context.target_version;
  EXPECT_EQ(check(model_checker, fixture("model-valid.json"), context).status,
            CheckStatus::no_action);

  context.current_name = "other-model";  // the same version of another package
  EXPECT_EQ(check(model_checker, fixture("model-valid.json"), context).status, CheckStatus::passed);

  context = model(files);
  context.current_artifact_id = context.artifact_id;
  EXPECT_EQ(check(model_checker, fixture("model-valid.json"), context).status,
            CheckStatus::no_action);
}

TEST_F(ManifestChecksTest, MinimumUpgradeAppliesWithinOnePackageName) {
  auto manifest = fixture("model-valid.json");
  manifest.at("min_upgrade_from") = "2.1.1";
  auto context = model(files);
  EXPECT_EQ(check(model_checker, manifest, context).code, ResultCode::rejected_upgrade_path);
  context.current_name = "other-model";
  EXPECT_EQ(check(model_checker, manifest, context).status, CheckStatus::passed);

  context.current_name.reset();
  const std::string bytes = manifest.dump();
  const auto held =
      model_checker.check_before_download(std::as_bytes(std::span(bytes)), {}, context);
  ASSERT_FALSE(held);
  EXPECT_EQ(held.error().code, Errc::not_found);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ManifestChecksTest, ModelSchemaAndUpgradeMetadata) {
  auto manifest = fixture("model-valid.json");
  EXPECT_EQ(check(model_checker, manifest, application(files)).code, ResultCode::rejected_channel);
  for (const auto& value : {Json(0), Json(1.0), Json("1")}) {
    manifest.at("schema_version") = value;
    EXPECT_EQ(check(model_checker, manifest, model(files)).code, ResultCode::rejected_manifest);
  }
  manifest.erase("schema_version");
  EXPECT_EQ(check(model_checker, manifest, model(files)).code, ResultCode::rejected_manifest);
  EXPECT_EQ(
      check(model_checker, Json{{"schema_version", 2}, {"channel", "model"}}, model(files)).code,
      ResultCode::rejected_incompatible);

  manifest = fixture("model-valid.json");
  manifest.at("model").at("version") = "2.3.0";
  EXPECT_EQ(check(model_checker, manifest, model(files)).code, ResultCode::rejected_manifest);
  manifest.at("model").at("version") = "2.2.0";
  manifest.at("min_upgrade_from") = "2.2.0";
  EXPECT_EQ(check(model_checker, manifest, model(files)).code, ResultCode::rejected_manifest);
  auto already_installed = model(files);
  already_installed.current = already_installed.target_version;
  EXPECT_EQ(check(model_checker, manifest, already_installed).code, ResultCode::rejected_manifest);
  manifest.at("min_upgrade_from") = "2.1.1";
  EXPECT_EQ(check(model_checker, manifest, model(files)).code, ResultCode::rejected_upgrade_path);
  auto initial = model(files);
  initial.current.reset();
  initial.floor.reset();
  EXPECT_EQ(check(model_checker, manifest, initial).status, CheckStatus::passed);
  manifest.at("min_upgrade_from") = "2.1.0";
  EXPECT_EQ(check(model_checker, manifest, model(files)).status, CheckStatus::passed);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ManifestChecksTest, ApplicationPathsReserveInstalledAndPartialPaths) {
  auto manifest = fixture("application-valid.json");
  const auto original_path = manifest.at("files").at(0).at("path").get<std::string>();
  manifest.at("files").at(0).at("path") = "./bin//run";
  EXPECT_EQ(check(app_checker, manifest, application(files)).status, CheckStatus::passed);

  for (const auto* path : {"/etc/run", "bin/../run", "manifest.json", "./manifest.json.sig/sub"}) {
    SCOPED_TRACE(path);
    manifest.at("files").at(0).at("path") = path;
    const auto rejected = check(app_checker, manifest, application(files));
    EXPECT_EQ(rejected.code, ResultCode::rejected_manifest);
    EXPECT_EQ(rejected.path, path);
  }

  manifest.at("files").at(0).at("path") = original_path;
  for (const auto* collision :
       {"bin/./run", "bin", "bin/run/sub", "bin/run.part", "bin/run.part/sub"}) {
    SCOPED_TRACE(collision);
    manifest.at("files").at(1).at("path") = collision;
    const auto rejected = check(app_checker, manifest, application(files));
    EXPECT_EQ(rejected.code, ResultCode::rejected_manifest);
    if (std::string_view(collision) == "bin") {
      EXPECT_EQ(rejected.path, "bin");
    }
  }

  manifest.at("files").at(0).at("path") = "sub/item";
  manifest.at("entrypoint") = "sub/item";
  manifest.at("files").at(1).at("path") = "sub.part/item";
  EXPECT_EQ(check(app_checker, manifest, application(files)).status, CheckStatus::passed);
  manifest.at("files").at(0).at("path") = "sub";
  manifest.at("entrypoint") = "sub";
  EXPECT_EQ(check(app_checker, manifest, application(files)).code, ResultCode::rejected_manifest);
  manifest.at("files").at(0).at("path") = "sub.part/item";
  manifest.at("entrypoint") = "sub.part/item";
  manifest.at("files").at(1).at("path") = "sub";
  EXPECT_EQ(check(app_checker, manifest, application(files)).code, ResultCode::rejected_manifest);
}

TEST_F(ManifestChecksTest, ModelPathsMustAlreadyBeNormalFormAndCannotShadowMetadata) {
  auto manifest = fixture("model-valid.json");
  for (const auto* path : {"./model.bin", "model.bin/", "share//model.bin", "/model.bin",
                           "share/../model.bin", "manifest.json.sig/file", "manifest.json"}) {
    SCOPED_TRACE(path);
    manifest.at("model").at("path") = path;
    EXPECT_EQ(check(model_checker, manifest, model(files)).code, ResultCode::rejected_manifest);
  }
  manifest.at("model").at("path") = std::string("mod\0el.bin", 10);
  EXPECT_EQ(check(model_checker, manifest, model(files)).code, ResultCode::rejected_manifest);
}

using PayloadFile = std::unique_ptr<FILE, int (*)(FILE*)>;

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ManifestChecksTest, VerifiesTheBorrowedCandidateBeforePublication) {
  const auto bytes = fixture("model-valid.json").dump();
  const auto accepted =
      model_checker.check_before_download(std::as_bytes(std::span(bytes)), {}, model(files));
  ASSERT_TRUE(accepted);
  ASSERT_EQ(accepted.value().outcome.status, CheckStatus::passed);
  const auto& manifest = accepted.value().manifest;
  if (!manifest) {
    FAIL() << "a passed check must return the parsed manifest";
  }
  const auto& entry = manifest->files.front();
  ASSERT_FALSE(entry.size);

  stage("model.bin.part", "abcd");
  const PayloadFile candidate{std::fopen((files / "model.bin.part").c_str(), "rb"), &std::fclose};
  ASSERT_TRUE(candidate);
  const int fd = ::fileno(candidate.get());
  ASSERT_EQ(::lseek(fd, 2, SEEK_SET), 2);
  ASSERT_TRUE(std::filesystem::remove(files / "model.bin.part"));
  stage("model.bin.part", "abce");

  const auto result = model_checker.check_staged_file(entry, fd, PayloadAttempt::initial);
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value(), CheckOutcome::pass());
  EXPECT_EQ(::lseek(fd, 0, SEEK_CUR), 2);
  EXPECT_FALSE(std::filesystem::exists(files / entry.path));
  EXPECT_TRUE(std::filesystem::exists(files / "model.bin.part"));

  const PayloadFile replacement{std::fopen((files / "model.bin.part").c_str(), "rb"), &std::fclose};
  ASSERT_TRUE(replacement);
  const auto mismatch =
      model_checker.check_staged_file(entry, ::fileno(replacement.get()), PayloadAttempt::initial);
  ASSERT_TRUE(mismatch);
  EXPECT_EQ(mismatch.value(), CheckOutcome::fetch_again("model.bin"));
  EXPECT_FALSE(mismatch.value().is_final());

  const auto retry = model_checker.check_staged_file(entry, ::fileno(replacement.get()),
                                                     PayloadAttempt::clean_refetch);
  ASSERT_TRUE(retry);
  EXPECT_EQ(retry.value().code, ResultCode::rejected_hash);
  EXPECT_EQ(retry.value().path, "model.bin");
  EXPECT_TRUE(retry.value().is_final());
  const auto corrected = model_checker.check_staged_file(entry, fd, PayloadAttempt::clean_refetch);
  ASSERT_TRUE(corrected);
  EXPECT_EQ(corrected.value(), CheckOutcome::pass());
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ManifestChecksTest, OpenAppPayloadChecksSignedSizeAndDigest) {
  auto json = fixture("application-valid.json");
  auto& listed = json.at("files").at(0);
  listed.at("path") = "bin/./run";
  listed.at("size") = 0;
  listed.at("sha256") = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
  const auto bytes = json.dump();
  const auto accepted =
      app_checker.check_before_download(std::as_bytes(std::span(bytes)), {}, application(files));
  ASSERT_TRUE(accepted);
  ASSERT_EQ(accepted.value().outcome.status, CheckStatus::passed);
  const auto& manifest = accepted.value().manifest;
  if (!manifest) {
    FAIL() << "a passed check must return the parsed manifest";
  }
  const auto& entry = manifest->files.front();

  stage("bin/run.part", "");
  const PayloadFile candidate{std::fopen((files / "bin/run.part").c_str(), "rb"), &std::fclose};
  ASSERT_TRUE(candidate);
  const auto fd = ::fileno(candidate.get());
  const auto empty = app_checker.check_staged_file(entry, fd, PayloadAttempt::initial);
  ASSERT_TRUE(empty);
  EXPECT_EQ(empty.value(), CheckOutcome::pass());

  auto wrong_digest = entry;
  wrong_digest.sha256.at(0) = '0';
  auto wrong_size = entry;
  wrong_size.size = 1;
  for (const auto& mismatched : {wrong_digest, wrong_size}) {
    const auto result = app_checker.check_staged_file(mismatched, fd, PayloadAttempt::initial);
    ASSERT_TRUE(result);
    EXPECT_EQ(result.value(), CheckOutcome::fetch_again("bin/run"));
  }

  stage("bin/run", "run\n");
  const PayloadFile final_file{std::fopen((files / "bin/run").c_str(), "rb"), &std::fclose};
  ASSERT_TRUE(final_file);
  const auto reused = app_checker.check_staged_file(entry, ::fileno(final_file.get()),
                                                    PayloadAttempt::clean_refetch);
  ASSERT_TRUE(reused);
  EXPECT_EQ(reused.value().code, ResultCode::rejected_hash);
  EXPECT_EQ(reused.value().path, "bin/run");
  const auto whole = app_checker.check_staged_files(*manifest, files, {"bin/run"});
  ASSERT_TRUE(whole);
  EXPECT_EQ(whole.value(), reused.value());
}

TEST_F(ManifestChecksTest, OpenPayloadIoErrorsAreNotMismatches) {
  const auto parsed =
      parse_manifest(fixture("application-valid.json").dump(), ChannelKind::application);
  ASSERT_TRUE(parsed);
  stage("run.part", "");
  const PayloadFile write_only{std::fopen((files / "run.part").c_str(), "ab"), &std::fclose};
  ASSERT_TRUE(write_only);
  const PayloadFile directory{std::fopen(files.c_str(), "rb"), &std::fclose};
  ASSERT_TRUE(directory);
  for (const int fd : {-1, ::fileno(write_only.get()), ::fileno(directory.get())}) {
    const auto result = app_checker.check_staged_file(parsed.value().files.front(), fd,
                                                      PayloadAttempt::clean_refetch);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::io_failed);
  }
}

TEST_F(ManifestChecksTest, RefetchDecisionPreservesFilesForTheDownloader) {
  const auto parsed = parse_manifest(fixture("model-valid.json").dump(), ChannelKind::model);
  ASSERT_TRUE(parsed);
  const auto& manifest = parsed.value();
  ASSERT_EQ(manifest.files.size(), 1U);
  EXPECT_FALSE(manifest.files.front().size);
  stage("model.bin", "abce");
  const auto first = model_checker.check_staged_files(manifest, files, {});
  ASSERT_TRUE(first);
  EXPECT_EQ(first.value(), CheckOutcome::fetch_again("model.bin"));
  EXPECT_TRUE(std::filesystem::exists(files / "model.bin"));

  // The downloader owns deletion, refetch and durable retry state.
  ASSERT_TRUE(std::filesystem::remove(files / "model.bin"));
  stage("model.bin", "abcf");
  const auto second = model_checker.check_staged_files(manifest, files, {"model.bin"});
  ASSERT_TRUE(second);
  EXPECT_EQ(second.value().code, ResultCode::rejected_hash);
  EXPECT_EQ(second.value().path, "model.bin");
  EXPECT_TRUE(second.value().is_final());
  stage("model.bin", "abcd");
  const auto corrected = model_checker.check_staged_files(manifest, files, {"model.bin"});
  ASSERT_TRUE(corrected);
  EXPECT_EQ(corrected.value().status, CheckStatus::passed);
}

TEST_F(ManifestChecksTest, AppSizeMismatchAndMissingPayloadAreDistinguished) {
  const auto parsed =
      parse_manifest(fixture("application-valid.json").dump(), ChannelKind::application);
  ASSERT_TRUE(parsed);
  stage("bin/run", "run\nextra");
  const auto wrong_size = app_checker.check_staged_files(parsed.value(), files, {});
  ASSERT_TRUE(wrong_size);
  EXPECT_EQ(wrong_size.value(), CheckOutcome::fetch_again("bin/run"));
  const auto again = app_checker.check_staged_files(parsed.value(), files, {"bin/run"});
  ASSERT_TRUE(again);
  EXPECT_EQ(again.value().code, ResultCode::rejected_hash);
  stage("bin/run", "run\n");
  const auto missing = app_checker.check_staged_files(parsed.value(), files, {});
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, Errc::not_found);
  stage("share/config.json", "{}\n");
  const auto valid = app_checker.check_staged_files(parsed.value(), files, {});
  ASSERT_TRUE(valid);
  EXPECT_EQ(valid.value().status, CheckStatus::passed);
}

TEST_F(ManifestChecksTest, SymlinksAreRejectedBeforeAndAfterDownload) {
  std::filesystem::create_directory(root / "outside");
  std::filesystem::create_directory_symlink(root / "outside", files / "share");
  const auto app = fixture("application-valid.json");
  const auto rejected = check(app_checker, app, application(files));
  EXPECT_EQ(rejected.code, ResultCode::rejected_manifest);
  EXPECT_EQ(rejected.path, "share/config.json");

  const auto app_manifest = parse_manifest(app.dump(), ChannelKind::application);
  ASSERT_TRUE(app_manifest);
  stage("bin/run", "run\n");
  const auto linked_directory = app_checker.check_staged_files(app_manifest.value(), files, {});
  ASSERT_TRUE(linked_directory);
  EXPECT_EQ(linked_directory.value().code, ResultCode::rejected_manifest);

  const auto parsed = parse_manifest(fixture("model-valid.json").dump(), ChannelKind::model);
  ASSERT_TRUE(parsed);
  std::filesystem::create_symlink(root / "outside" / "missing.bin", files / "model.bin");
  const auto link = model_checker.check_staged_files(parsed.value(), files, {});
  ASSERT_TRUE(link);
  EXPECT_EQ(link.value().code, ResultCode::rejected_manifest);
  std::filesystem::create_directory_symlink(files, root / "linked-files");
  const auto linked_stage =
      model_checker.check_staged_files(parsed.value(), root / "linked-files", {});
  ASSERT_TRUE(linked_stage);
  EXPECT_EQ(linked_stage.value().code, ResultCode::rejected_manifest);
}

TEST_F(ManifestChecksTest, RechecksStagingRootAndTemporaryFileSafety) {
  const auto json = fixture("model-valid.json");
  std::filesystem::create_symlink(root / "absent", files / "model.bin.part");
  EXPECT_EQ(check(model_checker, json, model(files)).code, ResultCode::rejected_manifest);
  EXPECT_TRUE(std::filesystem::is_symlink(files / "model.bin.part"));

  std::filesystem::create_directory_symlink(files, root / "linked-files");
  const auto with_dot = root / "linked-files" / ".";
  EXPECT_EQ(check(model_checker, json, model(with_dot)).code, ResultCode::rejected_manifest);
  const auto manifest = parse_manifest(json.dump(), ChannelKind::model);
  ASSERT_TRUE(manifest);
  const auto linked = model_checker.check_staged_files(manifest.value(), with_dot, {});
  ASSERT_TRUE(linked);
  EXPECT_EQ(linked.value().code, ResultCode::rejected_manifest);
}

TEST_F(ManifestChecksTest, NonRegularPayloadReturnsAnOperationalError) {
  const auto json = fixture("model-valid.json");
  const auto manifest = parse_manifest(json.dump(), ChannelKind::model);
  ASSERT_TRUE(manifest);
  const auto fifo = files / "model.bin";
  ASSERT_EQ(::mkfifo(fifo.c_str(), S_IRUSR | S_IWUSR), 0);
  const auto result = model_checker.check_staged_files(manifest.value(), files, {});
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Errc::io_failed);
  EXPECT_TRUE(std::filesystem::is_fifo(fifo));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ManifestChecksTest, BundleUsesSignedCompatibilityAndVersionBeforeInstall) {
  const CheckContext context{.channel = "stable-image",
                             .kind = ChannelKind::image,
                             .artifact_id = "example-bundle-id",
                             .target_name = "example-image",
                             .target_version = {.major = 4, .minor = 1, .patch = 0},
                             .current = Version{.major = 4, .minor = 0, .patch = 0},
                             .floor = Version{.major = 4, .minor = 0, .patch = 0},
                             .is_blocklisted = [](const Version&) { return false; },
                             .files_dir = {}};
  const BundleManifest bundle{
      .compatible = "example-compatible", .version = "4.1.0", .min_upgrade_from = "4.0.0"};
  const auto accepted = app_checker.check_bundle(bundle, context);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted.value().status, CheckStatus::passed);

  const auto wrong_compatible = app_checker.check_bundle(
      {.compatible = "different", .version = "4.1", .min_upgrade_from = {}}, context);
  ASSERT_TRUE(wrong_compatible);
  EXPECT_EQ(wrong_compatible.value().code, ResultCode::rejected_channel);
  const auto wrong_version = app_checker.check_bundle(
      {.compatible = "example-compatible", .version = "4.2.0", .min_upgrade_from = {}}, context);
  ASSERT_TRUE(wrong_version);
  EXPECT_EQ(wrong_version.value().code, ResultCode::rejected_manifest);
  const auto malformed = app_checker.check_bundle(
      {.compatible = "example-compatible", .version = "4.1", .min_upgrade_from = {}}, context);
  ASSERT_TRUE(malformed);
  EXPECT_EQ(malformed.value().code, ResultCode::rejected_manifest);
  const auto no_upgrade = app_checker.check_bundle(
      {.compatible = "example-compatible", .version = "4.1.0", .min_upgrade_from = "4.0.1"},
      context);
  ASSERT_TRUE(no_upgrade);
  EXPECT_EQ(no_upgrade.value().code, ResultCode::rejected_upgrade_path);
  auto lower = context;
  lower.target_version = {.major = 3, .minor = 9, .patch = 0};
  const auto below_floor = app_checker.check_bundle(
      {.compatible = "example-compatible", .version = "3.9.0", .min_upgrade_from = {}}, lower);
  ASSERT_TRUE(below_floor);
  EXPECT_EQ(below_floor.value().code, ResultCode::rejected_downgrade);
  const auto wrong_kind = app_checker.check_bundle(bundle, application(files));
  ASSERT_FALSE(wrong_kind);
  EXPECT_EQ(wrong_kind.error().code, Errc::invalid_argument);
}

TEST_F(ManifestChecksTest, InvalidContextIsAnOperationalError) {
  auto context = application(files);
  context.is_blocklisted = {};
  const auto invalid = app_checker.check_before_download({}, {}, context);
  ASSERT_FALSE(invalid);
  EXPECT_EQ(invalid.error().code, Errc::invalid_argument);
}

class FakeArtifactServer {
 public:
  void get_payload(const std::string& path) { requests_.push_back(path); }
  [[nodiscard]] std::size_t payload_requests() const { return requests_.size(); }

 private:
  std::vector<std::string> requests_;
};

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(ManifestChecksTest, FakeServerReceivesPayloadRequestsOnlyAfterPreDownloadPasses) {
  const FakeSignatureCheck failing{
      Unexpected<SignatureRejection>{{.reason = SignatureFailure::bad_signature, .message = {}}}};
  const ManifestChecker bad_signature{failing, ""};
  const auto app = fixture("application-valid.json");
  FakeArtifactServer server;
  const auto run = [&server](const ManifestChecker& checker, const Json& manifest,
                             const CheckContext& context) {
    const std::string bytes = manifest.dump();
    const auto gate = checker.check_before_download(std::as_bytes(std::span(bytes)), {}, context);
    ASSERT_TRUE(gate);
    if (gate.value().outcome.status != CheckStatus::passed) {
      return;
    }
    ASSERT_TRUE(gate.value().manifest);
    for (const auto& file : gate.value().manifest->files) {
      server.get_payload(file.path);
    }
  };

  run(bad_signature, app, application(files));
  EXPECT_EQ(server.payload_requests(), 0U);
  run(model_checker, app, application(files));
  EXPECT_EQ(server.payload_requests(), 0U);
  auto lower = application(files);
  lower.floor = Version{.major = 1, .minor = 4, .patch = 1};
  run(app_checker, app, lower);
  EXPECT_EQ(server.payload_requests(), 0U);
  lower.current = lower.target_version;
  run(app_checker, app, lower);
  EXPECT_EQ(server.payload_requests(), 0U);
  run(app_checker, app, application(files));
  EXPECT_EQ(server.payload_requests(), 2U);
}

}  // namespace
}  // namespace phm::runtime::verify
