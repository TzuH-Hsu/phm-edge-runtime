// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <span>
#include <string>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/result.hpp"

namespace phm::runtime::verify {

// The signing certificate of a manifest that passed verification.
struct SignerInfo {
  std::string channel;     // Raw Subject CN. The manifest checker matches the release layer.
  std::string subject;     // RFC 2253 one-line form, for logs only
  std::string issuer;      // RFC 2253 one-line form, for logs only
  std::string serial_hex;  // upper-case hexadecimal, for logs only

  friend bool operator==(const SignerInfo&, const SignerInfo&) = default;
};

// Why a signature was refused. Every reason maps to ResultCode::rejected_signature;
// the reason is for logs and tests.
enum class SignatureFailure : std::uint8_t {
  malformed,           // not DER CMS SignedData, content attached, or not exactly one signer
  bad_signature,       // the signature does not match the content
  untrusted,           // the signer is not a leaf issued directly by an eligible root
  revoked,             // the issuer key and signer serial are in the persisted deny policy
  revocation_unknown,  // reserved for callers of the earlier verifier interface
  bad_certificate,     // the signing certificate has no single usable Subject CN, or its
                       // keyUsage extension is present without digitalSignature
  wrong_role,          // installed manifest signer is for a different release layer
  wrong_release_kind,  // installed manifest has a missing or mismatched signed channel
};

struct SignatureRejection {
  SignatureFailure reason;
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::string message{};  // for logs; wording not stable
};

using VerifyResult = Result<SignerInfo, SignatureRejection>;

// The step-1 interface the manifest checks (#55) depend on, so their tests can
// use a fake. SignatureVerifier is the only production implementation.
class SignatureCheck {
 public:
  SignatureCheck() = default;
  SignatureCheck(const SignatureCheck&) = default;
  SignatureCheck& operator=(const SignatureCheck&) = default;
  SignatureCheck(SignatureCheck&&) = default;
  SignatureCheck& operator=(SignatureCheck&&) = default;
  virtual ~SignatureCheck() = default;
  // content: the bytes of manifest.json exactly as downloaded or stored.
  // signature_der: the bytes of manifest.json.sig.
  [[nodiscard]] virtual VerifyResult verify(std::span<const std::byte> content,
                                            std::span<const std::byte> signature_der) const = 0;
};

// The authenticated image supplies the first three inputs. The caller supplies
// a protected policy location on persistent storage, shared by all slots and
// trusted policy writers. All paths are explicit.
struct TrustPolicyPaths {
  std::filesystem::path roots;          // PEM bundle or a directory of regular *.pem files
  std::filesystem::path crls;           // concatenated full PEM CRLs
  std::filesystem::path retired_roots;  // one lowercase SPKI SHA-256 per line
  std::filesystem::path policy;         // persisted UTF-8 JSON v1
};

enum class PolicyOpen : std::uint8_t {
  deployed,   // requires an existing policy
  provision,  // permits creation from authenticated, approved cumulative inputs
};

struct RevokedCertificate {
  std::string issuer_spki_sha256;
  std::string serial;  // lowercase positive hexadecimal without padding

  friend auto operator<=>(const RevokedCertificate&, const RevokedCertificate&) = default;
};

struct DenyPolicy {
  std::set<RevokedCertificate> revoked_certificates;
  std::set<std::string> retired_root_spki_sha256;
};

// Immutable directory-release verifier. Certificate and CRL time windows do
// not gate verification. Reuse one instance for boot, activation and rollback.
class SignatureVerifier final : public SignatureCheck {
 public:
  // Validates and durably commits the cumulative deny policy before returning
  // a verifier. Policy and image input failures are operational errors. Block
  // activation and app startup on any such error; keep recovery polling active.
  [[nodiscard]] static Expected<std::unique_ptr<SignatureVerifier>> create(
      const TrustPolicyPaths& paths, PolicyOpen mode = PolicyOpen::deployed);

  SignatureVerifier(const SignatureVerifier&) = delete;
  SignatureVerifier& operator=(const SignatureVerifier&) = delete;
  SignatureVerifier(SignatureVerifier&&) = delete;
  SignatureVerifier& operator=(SignatureVerifier&&) = delete;
  ~SignatureVerifier() override;

  [[nodiscard]] VerifyResult verify(std::span<const std::byte> content,
                                    std::span<const std::byte> signature_der) const override;

  // Reverify original manifest bytes from an installed version directory and
  // match the signed channel and signer role to the layer before compatibility
  // checks. The caller resolves the version and owns activation and reporting.
  [[nodiscard]] VerifyResult verify_installed(const std::filesystem::path& version_dir,
                                              ChannelKind kind) const;

  // Committed denials, also available to consumers preparing native trust
  // inputs. This is not a signed CRL or proof of CRL coverage.
  [[nodiscard]] const DenyPolicy& deny_policy() const noexcept;

  [[nodiscard]] std::size_t root_count() const noexcept;  // for the start-up log
  [[nodiscard]] std::size_t crl_count() const noexcept;   // for the start-up log

 private:
  struct Impl;
  explicit SignatureVerifier(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace phm::runtime::verify
