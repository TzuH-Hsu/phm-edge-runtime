// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/verify/signature_verifier.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "phm/runtime/verify/manifest_checks.hpp"

namespace phm::runtime::verify {
namespace {

constexpr std::string_view kFixtureDir = PHM_TEST_SIGNATURE_DIR;

std::string read_fixture(std::string_view name) {
  std::ifstream stream(std::filesystem::path(kFixtureDir) / name, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::span<const std::byte> bytes(std::string_view value) { return std::as_bytes(std::span(value)); }

class SignatureVerifierTest : public testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (std::filesystem::temp_directory_path() / "runtime-trust-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }

  [[nodiscard]] std::filesystem::path policy() const { return directory_ / "policy.json"; }

  void write_policy(std::string_view content) const {
    std::ofstream output(policy());
    output << content;
    output.close();
    ASSERT_TRUE(output);
    std::filesystem::permissions(
        policy(), std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  }

  [[nodiscard]] Expected<std::unique_ptr<SignatureVerifier>> open(
      std::string_view trust = "trust-two", std::string_view revocations = "revocation-list.pem",
      std::string_view retired = "retired-none.txt",
      PolicyOpen mode = PolicyOpen::provision) const {
    const std::filesystem::path fixtures{kFixtureDir};
    return SignatureVerifier::create({.roots = fixtures / trust,
                                      .crls = fixtures / revocations,
                                      .retired_roots = fixtures / retired,
                                      .policy = policy()},
                                     mode);
  }

  [[nodiscard]] static VerifyResult verify(const SignatureVerifier& verifier,
                                           std::string_view name) {
    return verifier.verify(bytes(read_fixture("manifest.json")), bytes(read_fixture(name)));
  }

  static void expect_rejection(const SignatureVerifier& verifier, std::string_view name,
                               SignatureFailure reason) {
    const auto result = verify(verifier, name);
    ASSERT_FALSE(result) << name;
    EXPECT_EQ(result.error().reason, reason) << name;
  }

 private:
  std::filesystem::path directory_;
};

TEST_F(SignatureVerifierTest, ReturnsRawSignerAndAcceptsEitherTrustedRoot) {
  const auto verifier = open("roots.pem");
  ASSERT_TRUE(verifier) << verifier.error().message;
  EXPECT_EQ(verifier.value()->root_count(), 2);
  EXPECT_EQ(verifier.value()->crl_count(), 2);
  const auto first = verify(*verifier.value(), "sig-root-a.der");
  ASSERT_TRUE(first);
  EXPECT_EQ(first.value(), (SignerInfo{"phm-release-model", "CN=phm-release-model",
                                       "CN=Example Test Root root-a", "1000"}));
  const auto second = verify(*verifier.value(), "sig-root-b.der");
  ASSERT_TRUE(second);
  EXPECT_EQ(second.value().channel, "phm-release-model");
  const auto app = verify(*verifier.value(), "sig-app.der");
  ASSERT_TRUE(app);
  EXPECT_EQ(app.value().channel, "phm-release-app");
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(SignatureVerifierTest, ManifestCheckerUsesCommittedTrustPolicy) {
  const auto provisioned = open();
  ASSERT_TRUE(provisioned) << provisioned.error().message;
  const auto verifier =
      open("trust-two", "crls-before-revocation.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_TRUE(verifier) << verifier.error().message;
  const ManifestChecker checker{*verifier.value(), "example-compatible"};
  const CheckContext context{.channel = "stable-model",
                             .kind = ChannelKind::model,
                             .artifact_id = "example-model-id",
                             .target_name = "example-model",
                             .target_version = {.major = 2, .minor = 2, .patch = 0},
                             .current = std::nullopt,
                             .floor = std::nullopt,
                             .is_blocklisted = [](const Version&) { return false; },
                             .files_dir = directory()};
  const auto manifest = read_fixture("manifest.json");
  const auto accepted = checker.check_before_download(
      bytes(manifest), bytes(read_fixture("sig-root-a.der")), context);
  ASSERT_TRUE(accepted);
  ASSERT_EQ(accepted.value().outcome.status, CheckStatus::passed);
  const auto& parsed = accepted.value().manifest;
  if (!parsed) {
    FAIL() << "a passed check must return the parsed manifest";
  }
  std::ofstream(directory() / "model.bin", std::ios::binary) << "abcd";
  const auto staged = checker.check_staged_files(*parsed, directory(), {});
  ASSERT_TRUE(staged);
  EXPECT_EQ(staged.value().status, CheckStatus::passed);

  const auto rejected = checker.check_before_download(
      bytes(manifest), bytes(read_fixture("sig-revoked.der")), context);
  ASSERT_TRUE(rejected);
  EXPECT_EQ(rejected.value().outcome.code, ResultCode::rejected_signature);
  EXPECT_FALSE(rejected.value().manifest);
}

TEST_F(SignatureVerifierTest, ValidatesCertificateAndCrlWithoutWallClock) {
  const auto verifier = open();
  ASSERT_TRUE(verifier) << verifier.error().message;
  EXPECT_TRUE(verify(*verifier.value(), "sig-expired.der"));
  EXPECT_TRUE(verify(*verifier.value(), "sig-not-yet-valid.der"));
  expect_rejection(*verifier.value(), "sig-revoked.der", SignatureFailure::revoked);
}

TEST_F(SignatureVerifierTest, RejectsTamperingAndUntrustedSigner) {
  const auto verifier = open("trust-one", "root-a.crl.pem");
  ASSERT_TRUE(verifier) << verifier.error().message;
  EXPECT_TRUE(verify(*verifier.value(), "sig-root-a.der"));
  expect_rejection(*verifier.value(), "sig-root-b.der", SignatureFailure::untrusted);
  expect_rejection(*verifier.value(), "sig-unrelated.der", SignatureFailure::untrusted);
  const auto changed = verifier.value()->verify(bytes(read_fixture("manifest-tampered.json")),
                                                bytes(read_fixture("sig-root-a.der")));
  ASSERT_FALSE(changed);
  EXPECT_EQ(changed.error().reason, SignatureFailure::bad_signature);
}

TEST_F(SignatureVerifierTest, RequiresRevocationDataForEachIssuer) {
  const auto verifier = open("trust-two", "root-a.crl.pem");
  ASSERT_FALSE(verifier);
  EXPECT_EQ(verifier.error().code, Errc::config_invalid);
}

TEST_F(SignatureVerifierTest, RejectsAttachedMultipleSignerAndMalformedCms) {
  const auto verifier = open();
  ASSERT_TRUE(verifier) << verifier.error().message;
  expect_rejection(*verifier.value(), "sig-attached.der", SignatureFailure::malformed);
  expect_rejection(*verifier.value(), "sig-multiple.der", SignatureFailure::malformed);
  expect_rejection(*verifier.value(), "sig-pem.pem", SignatureFailure::malformed);
  for (const auto& invalid : {std::string{}, std::string("not a signature"),
                              read_fixture("sig-root-a.der") + "trailing"}) {
    const auto result =
        verifier.value()->verify(bytes(read_fixture("manifest.json")), bytes(invalid));
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().reason, SignatureFailure::malformed);
  }
}

TEST_F(SignatureVerifierTest, ReportsMissingConfiguration) {
  const auto missing_dir = open("absent-dir");
  ASSERT_FALSE(missing_dir);
  EXPECT_EQ(missing_dir.error().code, Errc::not_found);
  const auto missing_crl = open("trust-one", "absent-crl");
  ASSERT_FALSE(missing_crl);
  EXPECT_EQ(missing_crl.error().code, Errc::not_found);
}

TEST_F(SignatureVerifierTest, ReportsInvalidTrustAndRevocationLists) {
  const auto empty = open("trust-empty");
  ASSERT_FALSE(empty);
  EXPECT_EQ(empty.error().code, Errc::config_invalid);
  const auto leaf = open("trust-leaf");
  ASSERT_FALSE(leaf);
  EXPECT_EQ(leaf.error().code, Errc::config_invalid);
  EXPECT_NE(leaf.error().message.find("signer-a.pem"), std::string::npos);
  const auto crls = open("trust-two", "root-a.pem");
  ASSERT_FALSE(crls);
  EXPECT_EQ(crls.error().code, Errc::config_invalid);
}

TEST_F(SignatureVerifierTest, PersistsRevocationsAndRetiredRootsAcrossSlotRollback) {
  ASSERT_TRUE(open());
  const auto old_slot =
      open("trust-two", "crls-before-revocation.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_TRUE(old_slot) << old_slot.error().message;
  expect_rejection(*old_slot.value(), "sig-revoked.der", SignatureFailure::revoked);
  EXPECT_TRUE(verify(*old_slot.value(), "sig-serial-collision.der"));

  ASSERT_TRUE(open("trust-b", "root-b.crl.pem", "retired-a.txt", PolicyOpen::deployed));
  const auto rollback =
      open("trust-two", "revocation-list.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_TRUE(rollback) << rollback.error().message;
  EXPECT_EQ(rollback.value()->root_count(), 1);
  expect_rejection(*rollback.value(), "sig-root-a.der", SignatureFailure::untrusted);
  EXPECT_TRUE(verify(*rollback.value(), "sig-root-b.der"));

  const auto no_eligible_roots =
      open("trust-one", "empty.crl.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_TRUE(no_eligible_roots);
  EXPECT_EQ(no_eligible_roots.value()->root_count(), 0);
  expect_rejection(*no_eligible_roots.value(), "sig-root-a.der", SignatureFailure::untrusted);
}

TEST_F(SignatureVerifierTest, FailsClosedForInvalidCrlOrIntermediateSigner) {
  for (const auto* crl : {"wrong-key.crl.pem", "scoped.crl.pem", "delta.crl.pem",
                          "indirect.crl.pem", "hold.crl.pem"}) {
    const auto invalid = open("trust-one", crl);
    ASSERT_FALSE(invalid) << crl;
    EXPECT_EQ(invalid.error().code, Errc::config_invalid) << crl;
    EXPECT_FALSE(std::filesystem::exists(policy()));
  }
  const auto verifier = open();
  ASSERT_TRUE(verifier);
  expect_rejection(*verifier.value(), "sig-intermediate.der", SignatureFailure::untrusted);
}

TEST_F(SignatureVerifierTest, RequiresExplicitProvision) {
  const auto missing =
      open("trust-two", "revocation-list.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, Errc::not_found);
  EXPECT_FALSE(std::filesystem::exists(policy()));
}

TEST_F(SignatureVerifierTest, PreservesUnsupportedPolicy) {
  constexpr std::string_view future =
      R"({"format_version":2,"revoked_certificates":[],"retired_root_spki_sha256":[]})";
  write_policy(future);
  for (const auto mode : {PolicyOpen::deployed, PolicyOpen::provision}) {
    const auto result = open("trust-two", "revocation-list.pem", "retired-none.txt", mode);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::unsupported_format);
  }
  std::ifstream input(policy());
  const std::string preserved{std::istreambuf_iterator<char>(input), {}};
  EXPECT_EQ(preserved, future);
}

TEST_F(SignatureVerifierTest, RejectsDamagedPolicyAndIgnoresUncommittedTemporaryFiles) {
  for (
      const auto* invalid :
      {R"({"format_version":1,"format_version":1,"revoked_certificates":[],"retired_root_spki_sha256":[]})",
       R"({"format_version":1.0,"revoked_certificates":[],"retired_root_spki_sha256":[]})",
       R"({"format_version":1,"revoked_certificates":[],"retired_root_spki_sha256":[],"extra":0})",
       R"({"format_version":1,"retired_root_spki_sha256":[]})", "{"}) {
    write_policy(invalid);
    const auto result = open();
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::parse_failed);
  }
  std::filesystem::remove(policy());
  ASSERT_TRUE(open());
  std::ofstream(policy().string() + ".tmp") << "{\"format_version\":1";
  const auto reopened =
      open("trust-two", "crls-before-revocation.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_TRUE(reopened);
  expect_rejection(*reopened.value(), "sig-revoked.der", SignatureFailure::revoked);
}

TEST_F(SignatureVerifierTest, CommitFailureKeepsTheLastOfficialPolicy) {
  ASSERT_TRUE(open("trust-two", "crls-before-revocation.pem"));
  const auto temporary = policy().string() + ".tmp";
  std::filesystem::create_directory(temporary);
  const auto failed =
      open("trust-two", "revocation-list.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code, Errc::io_failed);

  std::ifstream input(policy());
  const std::string previous{std::istreambuf_iterator<char>(input), {}};
  EXPECT_NE(previous.find("\"revoked_certificates\": []"), std::string::npos);
  std::filesystem::remove(temporary);
  ASSERT_TRUE(open("trust-two", "revocation-list.pem", "retired-none.txt", PolicyOpen::deployed));
  const auto retry =
      open("trust-two", "crls-before-revocation.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_TRUE(retry);
  expect_rejection(*retry.value(), "sig-revoked.der", SignatureFailure::revoked);
}

TEST_F(SignatureVerifierTest, ConcurrentWritersKeepBothSetsOfDenials) {
  ASSERT_TRUE(open("trust-two", "crls-before-revocation.pem"));
  auto revocation = std::async(std::launch::async, [&] {
    return open("trust-two", "revocation-list.pem", "retired-none.txt", PolicyOpen::deployed);
  });
  const auto retirement = open("trust-b", "root-b.crl.pem", "retired-a.txt", PolicyOpen::deployed);
  ASSERT_TRUE(retirement);
  ASSERT_TRUE(revocation.get());
  const auto reopened =
      open("trust-two", "crls-before-revocation.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(reopened.value()->deny_policy().revoked_certificates.size(), 1);
  EXPECT_EQ(reopened.value()->deny_policy().retired_root_spki_sha256.size(), 1);
}

TEST_F(SignatureVerifierTest, RejectsUnprotectedPolicyAndInvalidRetirementInput) {
  const auto invalid = open("trust-two", "revocation-list.pem", "root-a.pem");
  ASSERT_FALSE(invalid);
  EXPECT_EQ(invalid.error().code, Errc::config_invalid);

  ASSERT_TRUE(open());
  std::filesystem::permissions(policy(), std::filesystem::perms::others_read,
                               std::filesystem::perm_options::add);
  const auto unprotected =
      open("trust-two", "revocation-list.pem", "retired-none.txt", PolicyOpen::deployed);
  ASSERT_FALSE(unprotected);
  EXPECT_EQ(unprotected.error().code, Errc::io_failed);
}

TEST_F(SignatureVerifierTest, RetainedVersionGateRejectsRevokedOnlyVersionAndWrongLayer) {
  const auto retained = directory() / "versions" / "2.2.0";
  std::filesystem::create_directories(retained);
  std::ofstream(retained / "manifest.json") << read_fixture("manifest.json");
  std::ofstream(retained / "manifest.json.sig", std::ios::binary)
      << read_fixture("sig-revoked.der");
  const auto verifier = open();
  ASSERT_TRUE(verifier);
  const auto revoked = verifier.value()->verify_installed(retained, ChannelKind::model);
  ASSERT_FALSE(revoked);
  EXPECT_EQ(revoked.error().reason, SignatureFailure::revoked);

  std::ofstream(retained / "manifest.json.sig", std::ios::binary) << read_fixture("sig-root-a.der");
  EXPECT_TRUE(verifier.value()->verify_installed(retained, ChannelKind::model));
  EXPECT_FALSE(verifier.value()->verify_installed(retained, ChannelKind::application));
  EXPECT_FALSE(verifier.value()->verify_installed(retained, ChannelKind::image));
}

TEST_F(SignatureVerifierTest, RetainedVersionGateChecksSignedReleaseKind) {
  const auto retained = directory() / "versions" / "2.2.0";
  std::filesystem::create_directories(retained);
  std::ofstream(retained / "manifest.json") << read_fixture("manifest.json");
  std::ofstream(retained / "manifest.json.sig", std::ios::binary) << read_fixture("sig-app.der");
  const auto verifier = open();
  ASSERT_TRUE(verifier);
  const auto mismatched = verifier.value()->verify_installed(retained, ChannelKind::application);
  ASSERT_FALSE(mismatched);
  EXPECT_EQ(mismatched.error().reason, SignatureFailure::wrong_release_kind);

  std::ofstream(retained / "manifest.json") << read_fixture("manifest-app.json");
  std::ofstream(retained / "manifest.json.sig", std::ios::binary)
      << read_fixture("sig-app-manifest.der");
  EXPECT_TRUE(verifier.value()->verify_installed(retained, ChannelKind::application));
}

}  // namespace
}  // namespace phm::runtime::verify
