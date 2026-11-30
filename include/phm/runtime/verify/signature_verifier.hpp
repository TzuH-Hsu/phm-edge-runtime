// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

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
  untrusted,           // the signer does not chain to a root in the trust root
  revoked,             // a certificate in the chain is on the revocation list
  revocation_unknown,  // the revocation list has no CRL from a CA in the chain
  bad_certificate,     // the signing certificate has no single usable Subject CN, or its
                       // keyUsage extension is present without digitalSignature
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

// Verifies detached CMS signatures against the roots in a trust root directory
// and the CRLs in a revocation list file. Certificate and CRL validity periods
// are never checked. Immutable after create(); verify() may be called from any
// number of threads at once.
class SignatureVerifier final : public SignatureCheck {
 public:
  // Loads every regular file whose name ends in ".pem" in trust_root_dir (not
  // recursive; each may hold one or more certificates) and every CRL in
  // revocation_list_file.
  [[nodiscard]] static Expected<std::unique_ptr<SignatureVerifier>> create(
      const std::filesystem::path& trust_root_dir,
      const std::filesystem::path& revocation_list_file);

  SignatureVerifier(const SignatureVerifier&) = delete;
  SignatureVerifier& operator=(const SignatureVerifier&) = delete;
  SignatureVerifier(SignatureVerifier&&) = delete;
  SignatureVerifier& operator=(SignatureVerifier&&) = delete;
  ~SignatureVerifier() override;

  [[nodiscard]] VerifyResult verify(std::span<const std::byte> content,
                                    std::span<const std::byte> signature_der) const override;

  [[nodiscard]] std::size_t root_count() const noexcept;  // for the start-up log
  [[nodiscard]] std::size_t crl_count() const noexcept;   // for the start-up log

 private:
  struct Impl;
  explicit SignatureVerifier(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace phm::runtime::verify
