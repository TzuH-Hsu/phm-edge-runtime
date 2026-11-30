// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/verify/signature_verifier.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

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
  static Expected<std::unique_ptr<SignatureVerifier>> open(
      std::string_view trust = "trust-two", std::string_view revocations = "revocation-list.pem") {
    const std::filesystem::path fixtures{kFixtureDir};
    return SignatureVerifier::create(fixtures / trust, fixtures / revocations);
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
};

TEST_F(SignatureVerifierTest, ReturnsRawSignerAndAcceptsEitherTrustedRoot) {
  const auto verifier = open();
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

TEST_F(SignatureVerifierTest, ValidatesCertificateAndCrlWithoutWallClock) {
  const auto verifier = open();
  ASSERT_TRUE(verifier) << verifier.error().message;
  EXPECT_TRUE(verify(*verifier.value(), "sig-expired.der"));
  EXPECT_TRUE(verify(*verifier.value(), "sig-not-yet-valid.der"));
  expect_rejection(*verifier.value(), "sig-revoked.der", SignatureFailure::revoked);
}

TEST_F(SignatureVerifierTest, RejectsTamperingAndUntrustedSigner) {
  const auto verifier = open("trust-one");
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
  ASSERT_TRUE(verifier) << verifier.error().message;
  expect_rejection(*verifier.value(), "sig-root-b.der", SignatureFailure::revocation_unknown);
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

}  // namespace
}  // namespace phm::runtime::verify
