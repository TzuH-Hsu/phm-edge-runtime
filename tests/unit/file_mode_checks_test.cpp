// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <nlohmann/json.hpp>
#include <vector>

#include "phm/runtime/verify/manifest_checks.hpp"
#include "support/download_test_fixture.hpp"

namespace phm::runtime::verify {
namespace {

namespace dl = download::test_support;
using Json = nlohmann::json;

Json fixture(std::string_view filename) {
  return Json::parse(
      dl::contents(std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / "manifest" / filename));
}

constexpr Version kCurrent{.major = 1, .minor = 3, .patch = 0};
constexpr Version kTarget{.major = 1, .minor = 4, .patch = 0};
constexpr std::string_view kAppManifest{"/api/edge/v1/files/example-app/manifest.json"};
constexpr std::string_view kAppSignature{"/api/edge/v1/files/example-app/manifest.json.sig"};

CheckContext app_context(const std::filesystem::path& files) {
  return {.channel = "app",
          .kind = ChannelKind::application,
          .artifact_id = "example-app-id",
          .target_name = "example-app",
          .target_version = kTarget,
          .current = kCurrent,
          .current_name = "example-app",
          .floor = kCurrent,
          .is_blocklisted = [](const Version&) { return false; },
          .files_dir = files};
}

void expect_rejection(const CheckOutcome& outcome, std::string_view path, std::string_view rule) {
  EXPECT_EQ(outcome.status, CheckStatus::rejected);
  EXPECT_EQ(outcome.code, ResultCode::rejected_manifest);
  EXPECT_EQ(outcome.path, path);
  EXPECT_NE(outcome.message.find(rule), std::string::npos);
}

TEST(FileModeChecksTest, AcceptsBothModesAndMatchesNormalizedListedPath) {
  auto json = fixture("application-valid.json");
  const auto manifest = parse_manifest(json.dump(), ChannelKind::application);
  ASSERT_TRUE(manifest);
  EXPECT_EQ(check_file_modes(manifest.value()), CheckOutcome::pass());
  EXPECT_EQ(check_entrypoint(manifest.value()), CheckOutcome::pass());

  using std::filesystem::perms;
  EXPECT_EQ(parse_file_mode(manifest.value().files.at(0).mode),
            perms::owner_all | perms::group_read | perms::group_exec | perms::others_read |
                perms::others_exec);
  EXPECT_EQ(parse_file_mode(manifest.value().files.at(1).mode),
            perms::owner_read | perms::owner_write | perms::group_read | perms::others_read);

  json.at("files").at(0).at("path") = "./bin//run";
  const auto normalized = parse_manifest(json.dump(), ChannelKind::application);
  ASSERT_TRUE(normalized);
  EXPECT_EQ(check_entrypoint(normalized.value()), CheckOutcome::pass());
}

TEST(FileModeChecksTest, ModelManifestSkipsApplicationFields) {
  const auto manifest = parse_manifest(fixture("model-valid.json").dump(), ChannelKind::model);
  ASSERT_TRUE(manifest);
  EXPECT_EQ(check_file_modes(manifest.value()), CheckOutcome::pass());
  EXPECT_EQ(check_entrypoint(manifest.value()), CheckOutcome::pass());
}

TEST(FileModeChecksTest, RejectsInvalidModesInManifestOrder) {
  const std::array invalid{Json(755),     Json("0777"), Json("755"),   Json("0600"),
                           Json(nullptr), Json(true),   Json("0644 "), Json("0o755")};
  auto json = fixture("application-valid.json");
  json.at("files").at(0).at("path") = "./bin/run";
  json.at("files").at(1).erase("mode");
  for (const auto& mode : invalid) {
    SCOPED_TRACE(mode.dump());
    json.at("files").at(0).at("mode") = mode;
    const auto manifest = parse_manifest(json.dump(), ChannelKind::application);
    ASSERT_TRUE(manifest);
    EXPECT_FALSE(parse_file_mode(manifest.value().files.at(0).mode));
    expect_rejection(check_file_modes(manifest.value()), "./bin/run", "files[0].mode");
  }

  json.at("files").at(0).at("mode") = "0755";
  const auto missing_mode = parse_manifest(json.dump(), ChannelKind::application);
  ASSERT_TRUE(missing_mode);
  EXPECT_FALSE(parse_file_mode(missing_mode.value().files.at(1).mode));
  expect_rejection(check_file_modes(missing_mode.value()), "share/config.json", "files[1].mode");
}

TEST(FileModeChecksTest, RejectsMissingEntrypoint) {
  auto json = fixture("application-valid.json");
  json.erase("entrypoint");
  const auto manifest = parse_manifest(json.dump(), ChannelKind::application);
  ASSERT_TRUE(manifest);
  expect_rejection(check_entrypoint(manifest.value()), "", "entrypoint");
}

TEST(FileModeChecksTest, RejectsInvalidEntrypointAndRetainsOriginalText) {
  const std::array invalid{Json(""),
                           Json("."),
                           Json("./bin/run"),
                           Json("bin/./run"),
                           Json("bin//run"),
                           Json("bin/run/"),
                           Json("/bin/run"),
                           Json("../bin/run"),
                           Json("bin/start"),
                           Json("share/config.json"),
                           Json(std::string{"bin/run\0suffix", 14}),
                           Json(1),
                           Json(nullptr)};
  auto json = fixture("application-valid.json");
  for (const auto& entrypoint : invalid) {
    SCOPED_TRACE(entrypoint.dump());
    json.at("entrypoint") = entrypoint;
    const auto manifest = parse_manifest(json.dump(), ChannelKind::application);
    ASSERT_TRUE(manifest);
    const auto text = entrypoint.is_string() ? entrypoint.get<std::string>() : entrypoint.dump();
    expect_rejection(check_entrypoint(manifest.value()), text, "entrypoint");
  }
}

using dl::DownloadTest;

TEST_F(DownloadTest, DispatchesLayerAndPathChecksBeforeApplicationFields) {
  const test::FakeSignatureCheck signature{
      SignerInfo{.channel = "phm-release-app", .subject = {}, .issuer = {}, .serial_hex = {}}};
  const ManifestChecker checker{signature, ""};
  const auto context = app_context(version_path() / "files");
  const auto check = [&](const Json& json) {
    const auto bytes = json.dump();
    return checker.check_before_download(std::as_bytes(std::span{bytes}), {}, context);
  };
  auto manifest = fixture("application-valid.json");
  manifest.at("files").at(0).at("mode") = 755;
  manifest.erase("entrypoint");
  manifest.at("channel") = "model";
  const auto layer = check(manifest);
  ASSERT_TRUE(layer);
  EXPECT_EQ(layer.value().outcome.code, ResultCode::rejected_channel);

  manifest.at("channel") = "app";
  manifest.at("files").at(0).at("path") = "../bin/run";
  const auto path = check(manifest);
  ASSERT_TRUE(path);
  expect_rejection(path.value().outcome, "../bin/run", "listed path");

  manifest.at("files").at(0).at("path") = "bin/run";
  const auto mode = check(manifest);
  ASSERT_TRUE(mode);
  expect_rejection(mode.value().outcome, "bin/run", "files[0].mode");
}

class ApplicationGate final : public download::ManifestGate {
 public:
  Expected<download::ManifestDecision> check_manifest(const update::ChannelTarget& /*target*/,
                                                      const download::ManifestPair& pair) override {
    const auto json = dl::contents(pair.manifest);
    const auto signature = dl::contents(pair.signature);
    const test::FakeSignatureCheck app_signer{
        SignerInfo{.channel = "phm-release-app", .subject = {}, .issuer = {}, .serial_hex = {}}};
    const ManifestChecker checker{app_signer, ""};
    const auto result = checker.check_before_download(
        std::as_bytes(std::span{json}), std::as_bytes(std::span{signature}),
        app_context(pair.manifest.parent_path() / "files"));
    if (!result) {
      return Unexpected<Error>{result.error()};
    }
    if (result.value().outcome.is_final()) {
      return download::ManifestDecision{.rejection = result.value().outcome.code, .files = {}};
    }
    const auto& manifest = result.value().manifest;
    if (!manifest) {
      return make_error(Errc::parse_failed, "manifest gate passed without a parsed manifest");
    }
    std::vector<download::ListedFile> files;
    for (const auto& file : manifest->files) {
      const auto path = normalise_listed_path(file.path);
      if (!path) {
        return make_error(Errc::parse_failed, "manifest gate passed an invalid path");
      }
      files.push_back({.path = *path, .size = file.size});
    }
    return download::ManifestDecision{.rejection = {}, .files = std::move(files)};
  }

  Expected<CheckOutcome> check_file(const update::ChannelTarget& /*target*/,
                                    const download::ListedFile& /*entry*/, int /*fd*/,
                                    PayloadAttempt /*attempt*/) override {
    ADD_FAILURE() << "A rejected manifest must never reach the payload gate";
    return make_error(Errc::invalid_argument, "unexpected payload check");
  }
};

class ApplicationManifestDownloadTest : public dl::DownloadTest {
 protected:
  void expect_no_payload_requests(const Json& manifest) {
    serve(kAppManifest, dl::full(manifest.dump()));
    serve(kAppSignature, dl::full("test signature"));
    const update::ChannelTarget application{.channel = "app",
                                            .artifact_id = "example-app-id",
                                            .name = "example-app",
                                            .version = kTarget,
                                            .manifest_url = std::string{kAppManifest},
                                            .signature_url = std::string{kAppSignature},
                                            .bundle_url = std::nullopt};
    ApplicationGate gate;
    const auto result = downloader().stage_directory_target(application, gate, {});
    expect_status(result, download::StageStatus::rejected);
    if (result) {
      EXPECT_EQ(result.value().rejection, ResultCode::rejected_manifest);
    }
    std::vector<std::string> urls;
    for (const auto& request : requests()) {
      urls.push_back(request.url);
    }
    EXPECT_EQ(urls, (std::vector{dl::absolute(kAppManifest), dl::absolute(kAppSignature)}));
    EXPECT_EQ(state_store().document().channels.at("app").current, kCurrent);
  }
};

TEST_F(ApplicationManifestDownloadTest, InvalidModeStopsBeforePayloadRequests) {
  auto json = fixture("application-valid.json");
  json.at("files").at(0).at("mode") = 755;
  expect_no_payload_requests(json);
}

TEST_F(ApplicationManifestDownloadTest, InvalidEntrypointStopsBeforePayloadRequests) {
  auto json = fixture("application-valid.json");
  json.at("entrypoint") = "./bin/run";
  expect_no_payload_requests(json);
}

}  // namespace
}  // namespace phm::runtime::verify
