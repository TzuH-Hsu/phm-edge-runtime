// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "phm/runtime/download/downloader.hpp"
#include "support/fake_clock.hpp"
#include "support/fake_http_transport.hpp"
#include "support/fake_signature_check.hpp"
#include "support/sequence_random_source.hpp"

namespace phm::runtime::download::test_support {

using namespace std::chrono_literals;
using test::FakeHttpReply;
using verify::CheckOutcome;
using verify::PayloadAttempt;

inline constexpr std::string_view kOrigin{"https://updates.example.com"};
inline constexpr std::string_view kTree{"/api/edge/v1/files/"};
inline constexpr std::string_view kManifestUrl{
    "/api/edge/v1/files/example-model/manifest.json?ticket=fixture"};
inline constexpr std::string_view kSignatureUrl{
    "/api/edge/v1/files/example-model/manifest.json.sig"};
inline constexpr std::string_view kPayloadUrl{"/api/edge/v1/files/example-model/model.bin"};
inline constexpr std::string_view kBundleUrl{"/api/edge/v1/files/example-image/bundle.raucb"};
inline constexpr std::string_view kStrongTag{"\"test-representation\""};
inline constexpr std::string_view kModelSha256{
    "88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589"};
inline constexpr std::string_view kEmptySha256{
    "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"};
inline constexpr Version kVersion{.major = 2, .minor = 2, .patch = 0};

inline std::string absolute(std::string_view path) { return std::string{kOrigin}.append(path); }

inline std::string contents(const std::filesystem::path& path) {
  std::ifstream file{path, std::ios::binary};
  EXPECT_TRUE(file) << path;
  return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

inline std::string fixture(std::string_view relative) {
  return contents(std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / "download" / relative);
}

inline void write_text(const std::filesystem::path& path, std::string_view payload) {
  std::ofstream file{path, std::ios::binary};
  file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
  file.close();
  ASSERT_TRUE(file) << path;
}

inline FakeHttpReply full(std::string body,
                          std::optional<std::string> tag = std::string{kStrongTag}) {
  return {.head = {.status = 200, .content_length = body.size(), .etag = std::move(tag)},
          .body = std::move(body)};
}

inline FakeHttpReply partial(std::uint64_t start, std::uint64_t total, std::string body) {
  return {.head = {.status = 206,
                   .content_range = ContentRange{.start = start, .end = total - 1, .total = total},
                   .content_length = total - start,
                   .etag = std::string{kStrongTag}},
          .body = std::move(body)};
}

inline FakeHttpReply error_reply(int status) {
  return {.head = {.status = status}, .body = "error response"};
}

class TestGate final : public ManifestGate {
 public:
  explicit TestGate(std::filesystem::path files) : files_{std::move(files)} {}

  [[nodiscard]] Expected<ManifestDecision> check_manifest(const update::ChannelTarget& /*target*/,
                                                          const ManifestPair& pair) override {
    EXPECT_EQ(contents(pair.manifest), fixture("model_2.2.0/manifest.json"));
    EXPECT_EQ(contents(pair.signature), fixture("model_2.2.0/manifest.json.sig"));
    ++manifest_checks_;
    return decision_;
  }

  [[nodiscard]] Expected<CheckOutcome> check_file(const update::ChannelTarget& /*target*/,
                                                  const ListedFile& entry, int fd,
                                                  PayloadAttempt attempt) override {
    attempts_.push_back(attempt);
    if (on_check_) {
      on_check_(files_ / entry.path);
    }
    if (read_failure_) {
      return make_error(Errc::io_failed, "test verifier read error");
    }
    // Exercise #55 with an entry from the fake preaccepted manifest.
    const verify::ManifestFile signed_entry{
        .path = entry.path, .sha256 = digest_, .size = entry.size, .mode = std::nullopt};
    const test::FakeSignatureCheck signature{verify::SignerInfo{
        .channel = "phm-release-model", .subject = {}, .issuer = {}, .serial_hex = {}}};
    const verify::ManifestChecker checker{signature, "example-compatible"};
    return checker.check_staged_file(signed_entry, fd, attempt);
  }

  void result(ManifestDecision decision) { decision_ = std::move(decision); }

  void signed_size(std::uint64_t size, std::string_view digest = kModelSha256) {
    decision_.files.at(0).size = size;
    digest_ = digest;
  }

  void read_failure(bool active) { read_failure_ = active; }

  void on_check(std::function<void(const std::filesystem::path&)> callback) {
    on_check_ = std::move(callback);
  }

  [[nodiscard]] int manifest_checks() const noexcept { return manifest_checks_; }
  [[nodiscard]] const std::vector<PayloadAttempt>& attempts() const noexcept { return attempts_; }

 private:
  std::filesystem::path files_;
  ManifestDecision decision_{.rejection = {}, .files = {{.path = "model.bin", .size = {}}}};
  std::string digest_{kModelSha256};
  std::vector<PayloadAttempt> attempts_;
  std::function<void(const std::filesystem::path&)> on_check_;
  bool read_failure_ = false;
  int manifest_checks_ = 0;
};

class DownloadTest : public ::testing::Test {
 protected:
  // GoogleTest assertion macros inflate the measured complexity.
  // NOLINTNEXTLINE(readability-function-cognitive-complexity)
  void SetUp() override {
    auto pattern = (std::filesystem::temp_directory_path() / "runtime-download-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    root_ = std::filesystem::canonical(pattern);
    staging_path_ = root_ / "staging";
    ASSERT_TRUE(std::filesystem::create_directory(staging_path_));
    options_.state_file = root_ / "state.json";
    options_.shipped_versions_file = root_ / "shipped.json";
    options_.channels = {{.name = "model", .kind = ChannelKind::model, .root_dir = root_},
                         {.name = "app", .kind = ChannelKind::application, .root_dir = root_},
                         {.name = "image", .kind = ChannelKind::image, .root_dir = std::nullopt}};
    write_text(options_.shipped_versions_file,
               R"({"format_version":1,"channels":{"model":"2.1.0","app":"1.3.0","image":null}})");
    ASSERT_NO_FATAL_FAILURE(registration("active"));
    auto endpoint = DownloadEndpoint::create(kOrigin, kTree);
    ASSERT_TRUE(endpoint);
    endpoint_ = std::make_unique<DownloadEndpoint>(std::move(endpoint).value());
    gate_ = std::make_unique<TestGate>(version_path() / "files");
    ASSERT_NO_FATAL_FAILURE(reopen());
  }

  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(root_, ignored);
  }

  void reopen() {
    downloader_.reset();
    registration_gate_.reset();
    backoff_.reset();
    staging_.reset();
    state_.reset();

    auto staging = StagingArea::open(staging_path_, std::array{root_});
    ASSERT_TRUE(staging) << staging.error().message;
    staging_ = std::make_unique<StagingArea>(std::move(staging).value());
    auto store = state::StateStore::open(options_, clock_);
    ASSERT_TRUE(store) << store.error().message;
    state_ = std::move(store).value();
    registration_file_.emplace(root_ / "registration.json");
    registration_gate_.emplace(*registration_file_, *state_);
    backoff_ = std::make_unique<Backoff>(10s, 60s, random_, clock_);
    downloader_ = std::make_unique<Downloader>(http_, *endpoint_, *staging_, *registration_gate_,
                                               *backoff_, *state_, clock_);
  }

  void registration(std::string_view status) {
    write_text(root_ / "registration.json",
               R"({"status":")" + std::string{status} + R"(","stop_reason":null})");
  }

  void manifest_pair() {
    serve(kManifestUrl, full(fixture("model_2.2.0/manifest.json")));
    serve(kSignatureUrl, full(fixture("model_2.2.0/manifest.json.sig")));
  }

  void serve(std::string_view path, FakeHttpReply reply) {
    http_.serve(absolute(path), std::move(reply));
  }

  [[nodiscard]] Expected<StageOutcome> stage(const std::stop_token& stop = {}) {
    return downloader().stage_directory_target(target(), gate(), stop);
  }

  [[nodiscard]] Expected<StageOutcome> image() {
    return downloader().stage_image_target({.channel = "image",
                                            .artifact_id = "example-image",
                                            .name = "test image",
                                            .version = Version{.major = 4, .minor = 1, .patch = 0},
                                            .manifest_url = {},
                                            .signature_url = {},
                                            .bundle_url = std::string{kBundleUrl}},
                                           {});
  }

  [[nodiscard]] std::filesystem::path version_path() const {
    return staging_path_ / "model" / "2.2.0";
  }

  [[nodiscard]] std::filesystem::path final_path() const {
    return version_path() / "files" / "model.bin";
  }

  [[nodiscard]] std::filesystem::path part_path() const {
    return version_path() / "files" / "model.bin.part";
  }

  [[nodiscard]] test::FakeClock& clock() { return clock_; }
  [[nodiscard]] TestGate& gate() { return *gate_; }
  [[nodiscard]] Downloader& downloader() { return *downloader_; }
  [[nodiscard]] Backoff& backoff() { return *backoff_; }
  [[nodiscard]] const auto& state_path() const { return options_.state_file; }
  [[nodiscard]] state::StateStore& state_store() { return *state_; }
  [[nodiscard]] const auto& requests() const { return http_.requests(); }
  [[nodiscard]] update::ChannelTarget& target() { return target_; }

  static void expect_error(const Expected<StageOutcome>& result, Errc code) {
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, code) << result.error().message;
  }

  static void expect_status(const Expected<StageOutcome>& result, StageStatus status) {
    ASSERT_TRUE(result) << result.error().message;
    EXPECT_EQ(result.value().status, status);
  }

  void expect_range(std::optional<std::uint64_t> offset,
                    const std::optional<std::string>& validator = {}) const {
    ASSERT_FALSE(requests().empty());
    EXPECT_EQ(requests().back().range_start, offset);
    EXPECT_EQ(requests().back().if_range, validator);
  }

  void interrupted_prefix(std::optional<std::string> tag = std::string{kStrongTag}) {
    manifest_pair();
    auto reply = full(fixture("model_2.2.0/model.bin"), std::move(tag));
    reply.cut_after = 2;
    serve(kPayloadUrl, std::move(reply));
    expect_error(stage(), Errc::network_failed);
    EXPECT_EQ(contents(part_path()), "ab");
    EXPECT_FALSE(std::filesystem::exists(final_path()));
    EXPECT_TRUE(gate().attempts().empty());
    clock().advance(60s);
  }

 private:
  std::filesystem::path root_;
  std::filesystem::path staging_path_;
  test::FakeClock clock_{WallTime{1767225600000ms}};
  test::SequenceRandomSource random_{};
  test::FakeHttpTransport http_;
  state::StateStoreOptions options_;
  std::unique_ptr<state::StateStore> state_;
  std::unique_ptr<DownloadEndpoint> endpoint_;
  std::unique_ptr<StagingArea> staging_;
  std::optional<RegistrationCacheFile> registration_file_;
  std::optional<RegistrationGate> registration_gate_;
  std::unique_ptr<Backoff> backoff_;
  std::unique_ptr<Downloader> downloader_;
  std::unique_ptr<TestGate> gate_;
  update::ChannelTarget target_{.channel = "model",
                                .artifact_id = "example-model",
                                .name = "test model",
                                .version = kVersion,
                                .manifest_url = std::string{kManifestUrl},
                                .signature_url = absolute(kSignatureUrl),
                                .bundle_url = std::nullopt};
};

}  // namespace phm::runtime::download::test_support
