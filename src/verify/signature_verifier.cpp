// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/verify/signature_verifier.hpp"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "verify/openssl_ptr.hpp"
#include "verify/policy_file.hpp"

namespace phm::runtime::verify {
namespace {

namespace fs = std::filesystem;

struct ErrorQueue {
  ErrorQueue() { ERR_clear_error(); }
  ~ErrorQueue() { ERR_clear_error(); }

  ErrorQueue(const ErrorQueue&) = delete;
  ErrorQueue& operator=(const ErrorQueue&) = delete;
  ErrorQueue(ErrorQueue&&) = delete;
  ErrorQueue& operator=(ErrorQueue&&) = delete;
};

std::string with_openssl_errors(std::string message) {
  for (auto code = ERR_get_error(); code != 0; code = ERR_get_error()) {
    std::array<char, 256> buffer{};
    ERR_error_string_n(code, buffer.data(), buffer.size());
    message.append(": ").append(buffer.data());
  }
  return message;
}

Unexpected<SignatureRejection> reject(SignatureFailure reason, std::string message) {
  return Unexpected<SignatureRejection>{
      {.reason = reason, .message = with_openssl_errors(std::move(message))}};
}

Unexpected<Error> path_error(Errc code, const fs::path& path, std::string_view message) {
  return make_error(code, with_openssl_errors(path.string() + ": " + std::string(message)));
}

Errc file_error(const std::error_code& error) {
  return error == std::errc::no_such_file_or_directory ? Errc::not_found : Errc::io_failed;
}

Expected<std::string> read_file(const fs::path& path) {
  std::error_code error;
  const auto status = fs::status(path, error);
  if (error) {
    return path_error(file_error(error), path, error.message());
  }
  if (!fs::is_regular_file(status)) {
    return path_error(Errc::io_failed, path, "expected a regular file");
  }
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return path_error(Errc::io_failed, path, "cannot open file");
  }
  std::string contents;
  std::array<char, 4096> buffer{};
  while (file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()))) {
    contents.append(buffer.data(), buffer.size());
  }
  if (!file.eof() || file.bad()) {
    return path_error(Errc::io_failed, path, "cannot read file");
  }
  contents.append(buffer.data(), static_cast<std::size_t>(file.gcount()));
  return contents;
}

detail::BioPtr memory_bio(const void* data, std::size_t size) {
  if (size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return {};
  }
  return detail::BioPtr{BIO_new_mem_buf(size == 0 ? "" : data, static_cast<int>(size))};
}

struct PemBoundaries {
  std::string_view begin;
  std::string_view end;
};

constexpr PemBoundaries kCertificate{.begin = "-----BEGIN CERTIFICATE-----",
                                     .end = "-----END CERTIFICATE-----"};
constexpr PemBoundaries kCrl{.begin = "-----BEGIN X509 CRL-----", .end = "-----END X509 CRL-----"};

template <typename AddBlock>
Expected<std::size_t> load_pem(const fs::path& path, PemBoundaries boundaries, AddBlock add,
                               bool allow_empty = false) {
  const auto contents = read_file(path);
  if (!contents) {
    return Unexpected<Error>{contents.error()};
  }

  std::size_t count = 0;
  std::string_view remaining = contents.value();
  auto start = remaining.find_first_not_of(" \t\r\n");
  while (start != std::string_view::npos) {
    remaining.remove_prefix(start);
    const auto end = remaining.find(boundaries.end, boundaries.begin.size());
    if (!remaining.starts_with(boundaries.begin) || end == std::string_view::npos) {
      return path_error(Errc::config_invalid, path, "invalid PEM block");
    }
    const auto block_size = end + boundaries.end.size();
    const auto bio = memory_bio(remaining.data(), block_size);
    if (!bio || !add(*bio)) {
      return path_error(Errc::config_invalid, path, "invalid PEM certificate or CRL");
    }
    ++count;
    remaining.remove_prefix(block_size);
    start = remaining.find_first_not_of(" \t\r\n");
  }
  if (count == 0 && !allow_empty) {
    return path_error(Errc::config_invalid, path, "no PEM blocks");
  }
  return count;
}

struct Root {
  detail::CertificatePtr certificate;
  detail::StorePtr store;
  std::string id;
  bool has_crl = false;
};

std::string spki_sha256(X509& cert) {
  constexpr std::size_t kSha256Size = 32;
  std::array<unsigned char, kSha256Size> digest{};
  unsigned int size = 0;
  unsigned char* encoded = nullptr;
  const auto encoded_size = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(&cert), &encoded);
  const std::unique_ptr<unsigned char, detail::OpenSslBufferDeleter> der{encoded};
  if (encoded_size <= 0 ||
      EVP_Digest(der.get(), static_cast<std::size_t>(encoded_size), digest.data(), &size,
                 EVP_sha256(), nullptr) != 1 ||
      size != digest.size()) {
    return {};
  }
  constexpr std::string_view kHex = "0123456789abcdef";
  constexpr unsigned int kNibble = 4;
  std::string text;
  for (const auto byte : digest) {
    text += kHex.at(byte >> kNibble);
    text += kHex.at(byte & 0x0fU);
  }
  return text;
}

std::string serial_hex(const ASN1_INTEGER* serial) {
  const detail::BnPtr number{ASN1_INTEGER_to_BN(serial, nullptr)};
  if (!number || BN_is_zero(number.get()) != 0 || BN_is_negative(number.get()) != 0) {
    return {};
  }
  const std::unique_ptr<char, detail::OpenSslBufferDeleter> hex{BN_bn2hex(number.get())};
  if (!hex) {
    return {};
  }
  std::string_view padded(hex.get());
  padded.remove_prefix(padded.find_first_not_of('0'));
  std::string text(padded);
  std::ranges::transform(text, text.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

bool add_root(std::vector<Root>& roots, BIO& bio) {
  detail::CertificatePtr cert{PEM_read_bio_X509(&bio, nullptr, nullptr, nullptr)};
  if (!cert || (X509_get_extension_flags(cert.get()) & EXFLAG_BCONS) == 0 ||
      X509_check_ca(cert.get()) == 0) {
    return false;
  }
  auto* key = X509_get0_pubkey(cert.get());
  auto id = spki_sha256(*cert);
  if (id.empty() || key == nullptr || X509_check_issued(cert.get(), cert.get()) != X509_V_OK ||
      X509_verify(cert.get(), key) != 1) {
    return false;
  }
  if (std::ranges::any_of(roots, [&](const Root& root) {
        return root.id == id && X509_cmp(root.certificate.get(), cert.get()) == 0;
      })) {
    return true;
  }
  detail::StorePtr store{X509_STORE_new()};
  if (!store || X509_STORE_set_flags(store.get(), X509_V_FLAG_NO_CHECK_TIME) != 1 ||
      X509_STORE_add_cert(store.get(), cert.get()) != 1) {
    return false;
  }
  roots.push_back({.certificate = std::move(cert), .store = std::move(store), .id = std::move(id)});
  return true;
}

Expected<std::vector<Root>> load_roots(const fs::path& path) {
  std::error_code error;
  const auto status = fs::status(path, error);
  if (error) {
    return path_error(file_error(error), path, error.message());
  }
  std::vector<Root> roots;
  const auto add = [&](BIO& bio) { return add_root(roots, bio); };
  if (fs::is_regular_file(status)) {
    const auto loaded = load_pem(path, kCertificate, add);
    if (!loaded) {
      return Unexpected<Error>{loaded.error()};
    }
    return roots;
  }
  for (fs::directory_iterator it(path, error), end; !error && it != end; it.increment(error)) {
    if (it->path().extension() != ".pem") {
      continue;
    }
    const auto file_status = it->symlink_status(error);
    if (error) {
      return path_error(file_error(error), it->path(), error.message());
    }
    if (!fs::is_regular_file(file_status)) {
      continue;
    }
    const auto loaded = load_pem(it->path(), kCertificate, add);
    if (!loaded) {
      return Unexpected<Error>{loaded.error()};
    }
  }
  if (error) {
    return path_error(file_error(error), path, error.message());
  }
  if (roots.empty()) {
    return path_error(Errc::config_invalid, path, "no PEM root certificates");
  }
  return roots;
}

Expected<Done> merge_retirements(const fs::path& path, DenyPolicy& policy) {
  const auto file = read_file(path);
  if (!file) {
    return Unexpected<Error>{file.error()};
  }
  std::string_view remaining = file.value();
  while (!remaining.empty()) {
    const auto end = remaining.find('\n');
    auto id = remaining.substr(0, end);
    if (id.ends_with('\r') && end != std::string_view::npos) {
      id.remove_suffix(1);
    }
    if (!detail::valid_spki(id)) {
      return path_error(Errc::config_invalid, path, "invalid retired root key identifier");
    }
    policy.retired_root_spki_sha256.emplace(id);
    remaining.remove_prefix(end == std::string_view::npos ? remaining.size() : end + 1);
  }
  return Done{};
}

bool full_crl(const X509_CRL& crl) {
  // Check time encodings without comparing their values with the wall clock.
  const auto* next_update = X509_CRL_get0_nextUpdate(&crl);
  if (ASN1_TIME_check(X509_CRL_get0_lastUpdate(&crl)) != 1 ||
      (next_update != nullptr && ASN1_TIME_check(next_update) != 1)) {
    return false;
  }
  // Complete direct CRLs need no issuing distribution point. An unrestricted
  // IDP is also acceptable. Any partitioning or delegation is out of profile.
  int critical = -1;
  const detail::OpenSslPtr<ISSUING_DIST_POINT, ISSUING_DIST_POINT_free> scope{
      static_cast<ISSUING_DIST_POINT*>(
          X509_CRL_get_ext_d2i(&crl, NID_issuing_distribution_point, &critical, nullptr))};
  if ((!scope && critical != -1) ||
      (scope && (scope->distpoint != nullptr || scope->onlysomereasons != nullptr ||
                 scope->indirectCRL != 0 || scope->onlyuser != 0 || scope->onlyCA != 0 ||
                 scope->onlyattr != 0))) {
    return false;
  }
  for (int index = 0; index < X509_CRL_get_ext_count(&crl); ++index) {
    auto* extension = X509_CRL_get_ext(&crl, index);
    const auto nid = OBJ_obj2nid(X509_EXTENSION_get_object(extension));
    if (nid == NID_delta_crl ||
        (X509_EXTENSION_get_critical(extension) != 0 && nid != NID_issuing_distribution_point &&
         nid != NID_authority_key_identifier && nid != NID_crl_number)) {
      return false;
    }
  }
  return true;
}

bool authorizes_crl(X509& root, X509_CRL& crl, const AUTHORITY_KEYID* authority) {
  const auto flags = X509_get_extension_flags(&root);
  return X509_NAME_cmp(X509_get_subject_name(&root), X509_CRL_get_issuer(&crl)) == 0 &&
         ((flags & EXFLAG_KUSAGE) == 0 || (X509_get_key_usage(&root) & KU_CRL_SIGN) != 0) &&
         (authority == nullptr || X509_check_akid(&root, authority) == X509_V_OK) &&
         X509_CRL_verify(&crl, X509_get0_pubkey(&root)) == 1;
}

bool permanent_revocation(const X509_REVOKED& revoked) {
  if (ASN1_TIME_check(X509_REVOKED_get0_revocationDate(&revoked)) != 1 ||
      X509_REVOKED_get_ext_by_NID(&revoked, NID_certificate_issuer, -1) >= 0) {
    return false;
  }
  for (int index = 0; index < X509_REVOKED_get_ext_count(&revoked); ++index) {
    auto* extension = X509_REVOKED_get_ext(&revoked, index);
    if (X509_EXTENSION_get_critical(extension) != 0) {
      return false;
    }
  }
  int critical = -1;
  const detail::OpenSslPtr<ASN1_ENUMERATED, ASN1_ENUMERATED_free> reason{
      static_cast<ASN1_ENUMERATED*>(
          X509_REVOKED_get_ext_d2i(&revoked, NID_crl_reason, &critical, nullptr))};
  if (!reason) {
    return critical == -1;
  }
  const auto code = ASN1_ENUMERATED_get(reason.get());
  return code >= CRL_REASON_UNSPECIFIED && code <= CRL_REASON_AA_COMPROMISE &&
         code != CRL_REASON_CERTIFICATE_HOLD && code != CRL_REASON_REMOVE_FROM_CRL &&
         code != CRL_REASON_CERTIFICATE_HOLD + 1;
}

bool add_crl(std::vector<Root>& roots, DenyPolicy& policy, BIO& bio) {
  const detail::CrlPtr crl{PEM_read_bio_X509_CRL(&bio, nullptr, nullptr, nullptr)};
  if (!crl || !full_crl(*crl)) {
    return false;
  }
  int critical = -1;
  const detail::OpenSslPtr<AUTHORITY_KEYID, AUTHORITY_KEYID_free> authority{
      static_cast<AUTHORITY_KEYID*>(
          X509_CRL_get_ext_d2i(crl.get(), NID_authority_key_identifier, &critical, nullptr))};
  if (!authority && critical != -1) {
    return false;
  }
  auto issuer = std::ranges::find_if(roots, [&](const Root& root) {
    return authorizes_crl(*root.certificate, *crl, authority.get());
  });
  if (issuer == roots.end() || issuer->has_crl) {
    return false;
  }
  const auto* entries = X509_CRL_get_REVOKED(crl.get());
  for (int index = 0; index < sk_X509_REVOKED_num(entries); ++index) {
    const auto* entry = sk_X509_REVOKED_value(entries, index);
    auto serial = serial_hex(X509_REVOKED_get0_serialNumber(entry));
    if (serial.empty() || !permanent_revocation(*entry)) {
      return false;
    }
    policy.revoked_certificates.insert(
        {.issuer_spki_sha256 = issuer->id, .serial = std::move(serial)});
  }
  for (auto& root : roots) {
    // A CRL still has to be authorized by the certificate's subject and key.
    if (root.id == issuer->id && authorizes_crl(*root.certificate, *crl, authority.get())) {
      root.has_crl = true;
    }
  }
  return true;
}

bool is_canonical_der(CMS_ContentInfo& cms, std::span<const std::byte> der) {
  unsigned char* encoded = nullptr;
  const int encoded_size = i2d_CMS_ContentInfo(&cms, &encoded);
  const std::unique_ptr<unsigned char, detail::OpenSslBufferDeleter> buffer{encoded};
  return buffer && encoded_size > 0 && static_cast<std::size_t>(encoded_size) == der.size() &&
         std::memcmp(buffer.get(), der.data(), der.size()) == 0;
}

detail::CmsPtr read_cms(std::span<const std::byte> der) {
  const auto input = memory_bio(der.data(), der.size());
  if (!input || der.empty()) {
    return {};
  }
  detail::CmsPtr cms{d2i_CMS_bio(input.get(), nullptr)};
  if (!cms || OBJ_obj2nid(CMS_get0_type(cms.get())) != NID_pkcs7_signed ||
      CMS_is_detached(cms.get()) != 1 ||
      sk_CMS_SignerInfo_num(CMS_get0_SignerInfos(cms.get())) != 1 || !is_canonical_der(*cms, der)) {
    return {};
  }
  return cms;
}

bool directly_issued(X509& signer, const Root& root) {
  const detail::StoreContextPtr context{X509_STORE_CTX_new()};
  return context && X509_check_issued(root.certificate.get(), &signer) == X509_V_OK &&
         X509_STORE_CTX_init(context.get(), root.store.get(), &signer, nullptr) == 1 &&
         X509_verify_cert(context.get()) == 1 &&
         sk_X509_num(X509_STORE_CTX_get0_chain(context.get())) == 2;
}

std::size_t string_length(const ASN1_STRING& value) {
#if OPENSSL_VERSION_PREREQ(4, 1)
  return ASN1_STRING_get_length(&value);
#else
  return static_cast<std::size_t>(std::max(ASN1_STRING_length(&value), 0));
#endif
}

std::optional<std::string> read_common_name(const X509_NAME& name) {
  const auto index = X509_NAME_get_index_by_NID(&name, NID_commonName, -1);
  if (index < 0 || X509_NAME_get_index_by_NID(&name, NID_commonName, index) >= 0) {
    return std::nullopt;
  }
  const auto* value = X509_NAME_ENTRY_get_data(X509_NAME_get_entry(&name, index));
  const auto type = ASN1_STRING_type(value);
  const auto size = string_length(*value);
  if (size == 0 ||
      (type != V_ASN1_UTF8STRING && type != V_ASN1_PRINTABLESTRING && type != V_ASN1_IA5STRING)) {
    return std::nullopt;
  }
  // String data uses unsigned bytes; retain the original CN encoding verbatim.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const auto* data = reinterpret_cast<const char*>(ASN1_STRING_get0_data(value));
  return std::string(data, size);
}

bool allows_signing(const X509& signer) {
  int critical = -1;
  const detail::BitStringPtr usage{
      static_cast<ASN1_BIT_STRING*>(X509_get_ext_d2i(&signer, NID_key_usage, &critical, nullptr))};
  // digitalSignature is bit 0. An absent extension imposes no restriction.
  return usage ? ASN1_BIT_STRING_get_bit(usage.get(), 0) == 1 : critical == -1;
}

std::optional<std::string> print_name(const X509_NAME& name) {
  const detail::BioPtr bio{BIO_new(BIO_s_mem())};
  if (!bio || X509_NAME_print_ex(bio.get(), &name, 0, XN_FLAG_RFC2253) < 0) {
    return std::nullopt;
  }
  const char* data = nullptr;
  const auto count = BIO_get_mem_data(bio.get(), &data);
  if (count < 0) {
    return std::nullopt;
  }
  return count == 0 ? std::string{} : std::string(data, static_cast<std::size_t>(count));
}

VerifyResult read_signer_info(X509& signer) {
  const auto* subject = X509_get_subject_name(&signer);
  const auto* issuer = X509_get_issuer_name(&signer);
  if (subject == nullptr || issuer == nullptr || !allows_signing(signer)) {
    return reject(SignatureFailure::bad_certificate, "invalid certificate name or key usage");
  }
  auto common_name = read_common_name(*subject);
  if (!common_name) {
    return reject(SignatureFailure::bad_certificate, "expected exactly one usable Subject CN");
  }
  auto subject_text = print_name(*subject);
  auto issuer_text = print_name(*issuer);
  const detail::BnPtr serial{ASN1_INTEGER_to_BN(X509_get0_serialNumber(&signer), nullptr)};
  const std::unique_ptr<char, detail::OpenSslBufferDeleter> serial_text{
      serial ? BN_bn2hex(serial.get()) : nullptr};
  if (!subject_text || !issuer_text || !serial_text) {
    return reject(SignatureFailure::bad_certificate, "cannot read certificate details");
  }
  return SignerInfo{.channel = std::move(*common_name),
                    .subject = std::move(*subject_text),
                    .issuer = std::move(*issuer_text),
                    .serial_hex = serial_text.get()};
}

bool matches_release_kind(std::string_view content, std::string_view kind) {
  if (content.find('\0') != std::string_view::npos) {
    return false;
  }
  using Json = nlohmann::json;
  bool seen_channel = false;
  bool duplicate_channel = false;
  const auto observe_channel = [&](int depth, Json::parse_event_t event, Json& value) {
    if (depth == 1 && event == Json::parse_event_t::key && value == "channel") {
      duplicate_channel = seen_channel;
      seen_channel = true;
    }
    return true;
  };
  const auto manifest = Json::parse(content, observe_channel, false);
  const auto channel = manifest.find("channel");
  return !duplicate_channel && channel != manifest.end() && *channel == kind;
}

}  // namespace

struct SignatureVerifier::Impl {
  std::vector<Root> roots;
  DenyPolicy policy;
  std::size_t crl_count = 0;
};

SignatureVerifier::SignatureVerifier(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SignatureVerifier::~SignatureVerifier() = default;

Expected<std::unique_ptr<SignatureVerifier>> SignatureVerifier::create(
    const TrustPolicyPaths& paths, PolicyOpen mode) {
  const ErrorQueue errors;
  auto impl = std::make_unique<Impl>();
  auto policy = detail::commit_policy(paths.policy, mode, [&](DenyPolicy& deny) -> Expected<Done> {
    auto roots = load_roots(paths.roots);
    if (!roots) {
      return Unexpected<Error>{roots.error()};
    }
    auto retired = merge_retirements(paths.retired_roots, deny);
    if (!retired) {
      return retired;
    }
    auto& candidates = roots.value();
    const auto retired_root = [&](const Root& root) {
      return deny.retired_root_spki_sha256.contains(root.id);
    };
    const auto crls = load_pem(
        paths.crls, kCrl, [&](BIO& bio) { return add_crl(candidates, deny, bio); },
        std::ranges::all_of(candidates, retired_root));
    if (!crls) {
      return Unexpected<Error>{crls.error()};
    }
    std::erase_if(candidates, retired_root);
    if (!std::ranges::all_of(candidates, &Root::has_crl)) {
      return path_error(Errc::config_invalid, paths.crls, "missing complete CRL for eligible root");
    }
    impl->roots = std::move(candidates);
    impl->crl_count = crls.value();
    return Done{};
  });
  if (!policy) {
    return Unexpected<Error>{policy.error()};
  }
  impl->policy = std::move(policy.value());
  return std::unique_ptr<SignatureVerifier>(new SignatureVerifier(std::move(impl)));
}

VerifyResult SignatureVerifier::verify(std::span<const std::byte> content,
                                       std::span<const std::byte> signature_der) const {
  const ErrorQueue errors;
  const auto cms = read_cms(signature_der);
  if (!cms) {
    return reject(SignatureFailure::malformed, "expected detached DER CMS with one signer");
  }
  const auto input = memory_bio(content.data(), content.size());
  // Check the signature before applying our own certificate chain policy.
  constexpr unsigned int kFlags = CMS_BINARY | CMS_NO_SIGNER_CERT_VERIFY;
  if (!input || CMS_verify(cms.get(), nullptr, nullptr, input.get(), nullptr, kFlags) != 1) {
    return reject(SignatureFailure::bad_signature, "detached signature verification failed");
  }
  const detail::SignerStackPtr signers{CMS_get0_signers(cms.get())};
  auto* signer = signers ? sk_X509_value(signers.get(), 0) : nullptr;
  if (signer == nullptr) {
    return reject(SignatureFailure::bad_certificate, "missing signer certificate");
  }
  const auto serial = serial_hex(X509_get0_serialNumber(signer));
  if (serial.empty() || (X509_get_extension_flags(signer) & (EXFLAG_CA | EXFLAG_INVALID)) != 0) {
    return reject(SignatureFailure::bad_certificate, "expected a leaf with a positive serial");
  }
  const auto issuer = std::ranges::find_if(
      impl_->roots, [&](const Root& root) { return directly_issued(*signer, root); });
  if (issuer == impl_->roots.end()) {
    return reject(SignatureFailure::untrusted, "expected direct issuance by an eligible root");
  }
  if (impl_->policy.revoked_certificates.contains(
          {.issuer_spki_sha256 = issuer->id, .serial = serial})) {
    return reject(SignatureFailure::revoked, "signer revoked by persisted policy");
  }
  return read_signer_info(*signer);
}

VerifyResult SignatureVerifier::verify_installed(const fs::path& version_dir,
                                                 ChannelKind kind) const {
  const ErrorQueue errors;
  if (kind != ChannelKind::application && kind != ChannelKind::model) {
    return reject(SignatureFailure::wrong_role, "expected an application or model release");
  }
  const auto content = read_file(version_dir / "manifest.json");
  if (!content) {
    return reject(SignatureFailure::malformed, content.error().message);
  }
  const auto signature = read_file(version_dir / "manifest.json.sig");
  if (!signature) {
    return reject(SignatureFailure::malformed, signature.error().message);
  }
  auto result = verify(std::as_bytes(std::span(content.value())),
                       std::as_bytes(std::span(signature.value())));
  const std::string_view role =
      kind == ChannelKind::application ? "phm-release-app" : "phm-release-model";
  if (!result) {
    return result;
  }
  if (result.value().channel != role) {
    return reject(SignatureFailure::wrong_role, "signer role does not match retained release kind");
  }
  const std::string_view release_kind = kind == ChannelKind::application ? "app" : "model";
  if (!matches_release_kind(content.value(), release_kind)) {
    return reject(SignatureFailure::wrong_release_kind,
                  "signed channel does not match retained release kind");
  }
  return result;
}

const DenyPolicy& SignatureVerifier::deny_policy() const noexcept { return impl_->policy; }

std::size_t SignatureVerifier::root_count() const noexcept { return impl_->roots.size(); }
std::size_t SignatureVerifier::crl_count() const noexcept { return impl_->crl_count; }

}  // namespace phm::runtime::verify
