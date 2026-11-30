// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/verify/signature_verifier.hpp"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "verify/openssl_ptr.hpp"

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
Expected<std::size_t> load_pem(X509_STORE& store, const fs::path& path, PemBoundaries boundaries,
                               AddBlock add) {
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
    if (!bio || !add(store, *bio)) {
      return path_error(Errc::config_invalid, path, "invalid PEM certificate or CRL");
    }
    ++count;
    remaining.remove_prefix(block_size);
    start = remaining.find_first_not_of(" \t\r\n");
  }
  if (count == 0) {
    return path_error(Errc::config_invalid, path, "no PEM blocks");
  }
  return count;
}

bool add_root(X509_STORE& store, BIO& bio) {
  const detail::CertificatePtr cert{PEM_read_bio_X509(&bio, nullptr, nullptr, nullptr)};
  if (!cert || (X509_get_extension_flags(cert.get()) & EXFLAG_BCONS) == 0 ||
      X509_check_ca(cert.get()) == 0) {
    return false;
  }
  // A matching subject and issuer alone does not make a trust anchor self-signed.
  auto* key = X509_get0_pubkey(cert.get());
  return X509_check_issued(cert.get(), cert.get()) == X509_V_OK && key != nullptr &&
         X509_verify(cert.get(), key) == 1 && X509_STORE_add_cert(&store, cert.get()) == 1;
}

bool add_crl(X509_STORE& store, BIO& bio) {
  const detail::CrlPtr crl{PEM_read_bio_X509_CRL(&bio, nullptr, nullptr, nullptr)};
  return crl && X509_STORE_add_crl(&store, crl.get()) == 1;
}

Expected<std::size_t> load_roots(X509_STORE& store, const fs::path& directory) {
  std::error_code error;
  std::size_t count = 0;
  for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
    const auto& path = it->path();
    if (path.extension() != ".pem") {
      continue;
    }
    const auto status = it->symlink_status(error);
    if (error) {
      return path_error(file_error(error), path, error.message());
    }
    if (fs::is_regular_file(status)) {
      const auto added = load_pem(store, path, kCertificate, add_root);
      if (!added) {
        return Unexpected<Error>{added.error()};
      }
      count += added.value();
    }
  }
  if (error) {
    return path_error(file_error(error), directory, error.message());
  }
  if (count == 0) {
    return path_error(Errc::config_invalid, directory, "no PEM root certificates");
  }
  return count;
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

std::optional<SignatureRejection> check_chain(CMS_ContentInfo& cms, X509& signer,
                                              X509_STORE& store) {
  const detail::CertificateStackPtr untrusted{CMS_get1_certs(&cms)};
  const detail::StoreContextPtr context{X509_STORE_CTX_new()};
  if (!context || X509_STORE_CTX_init(context.get(), &store, &signer, untrusted.get()) != 1) {
    return SignatureRejection{
        .reason = SignatureFailure::untrusted,
        .message = with_openssl_errors("cannot initialize trust verification")};
  }
  if (X509_verify_cert(context.get()) == 1) {
    return std::nullopt;
  }
  const auto error = X509_STORE_CTX_get_error(context.get());
  auto reason = SignatureFailure::untrusted;
  if (error == X509_V_ERR_CERT_REVOKED) {
    reason = SignatureFailure::revoked;
  } else if (error == X509_V_ERR_UNABLE_TO_GET_CRL) {
    reason = SignatureFailure::revocation_unknown;
  }
  return SignatureRejection{.reason = reason,
                            .message = with_openssl_errors(X509_verify_cert_error_string(error))};
}

std::optional<std::string> read_common_name(const X509_NAME& name) {
  const auto index = X509_NAME_get_index_by_NID(&name, NID_commonName, -1);
  if (index < 0 || X509_NAME_get_index_by_NID(&name, NID_commonName, index) >= 0) {
    return std::nullopt;
  }
  const auto* value = X509_NAME_ENTRY_get_data(X509_NAME_get_entry(&name, index));
  const auto type = ASN1_STRING_type(value);
  const auto size = ASN1_STRING_length(value);
  if (size <= 0 ||
      (type != V_ASN1_UTF8STRING && type != V_ASN1_PRINTABLESTRING && type != V_ASN1_IA5STRING)) {
    return std::nullopt;
  }
  // String data uses unsigned bytes; retain the original CN encoding verbatim.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const auto* data = reinterpret_cast<const char*>(ASN1_STRING_get0_data(value));
  return std::string(data, static_cast<std::size_t>(size));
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

}  // namespace

struct SignatureVerifier::Impl {
  detail::StorePtr trust;
  std::size_t root_count;
  std::size_t crl_count;
};

SignatureVerifier::SignatureVerifier(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SignatureVerifier::~SignatureVerifier() = default;

Expected<std::unique_ptr<SignatureVerifier>> SignatureVerifier::create(
    const fs::path& trust_root_dir, const fs::path& revocation_list_file) {
  const ErrorQueue errors;
  detail::StorePtr store{X509_STORE_new()};
  constexpr unsigned long kFlags =
      X509_V_FLAG_CRL_CHECK | X509_V_FLAG_CRL_CHECK_ALL | X509_V_FLAG_NO_CHECK_TIME;
  if (!store || X509_STORE_set_flags(store.get(), kFlags) != 1) {
    return path_error(Errc::io_failed, trust_root_dir, "cannot initialize trust store");
  }
  const auto roots = load_roots(*store, trust_root_dir);
  if (!roots) {
    return Unexpected<Error>{roots.error()};
  }
  const auto crls = load_pem(*store, revocation_list_file, kCrl, add_crl);
  if (!crls) {
    return Unexpected<Error>{crls.error()};
  }
  auto impl = std::make_unique<Impl>(
      Impl{.trust = std::move(store), .root_count = roots.value(), .crl_count = crls.value()});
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
  if (!input ||
      CMS_verify(cms.get(), nullptr, impl_->trust.get(), input.get(), nullptr, kFlags) != 1) {
    return reject(SignatureFailure::bad_signature, "detached signature verification failed");
  }
  const detail::SignerStackPtr signers{CMS_get0_signers(cms.get())};
  auto* signer = signers ? sk_X509_value(signers.get(), 0) : nullptr;
  if (signer == nullptr) {
    return reject(SignatureFailure::bad_certificate, "missing signer certificate");
  }
  auto failure = check_chain(*cms, *signer, *impl_->trust);
  if (failure) {
    return Unexpected<SignatureRejection>{std::move(*failure)};
  }
  return read_signer_info(*signer);
}

std::size_t SignatureVerifier::root_count() const noexcept { return impl_->root_count; }
std::size_t SignatureVerifier::crl_count() const noexcept { return impl_->crl_count; }

}  // namespace phm::runtime::verify
