// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

#include "phm/runtime/error.hpp"

namespace phm::runtime::download {

// Policy derived from provisioning.server_url and update.download_base_path.
class DownloadEndpoint {
 public:
  [[nodiscard]] static Expected<DownloadEndpoint> create(std::string_view origin,
                                                         std::string_view base_path);
  // Absolute HTTPS or site-relative URL strictly beneath the configured base.
  [[nodiscard]] Expected<std::string> admit(std::string_view url) const;

 private:
  DownloadEndpoint(std::string origin, std::string host, std::string port, std::string base_path);

  std::string origin_;
  std::string host_;
  std::string port_;
  std::string base_path_;
};

// Resolve a normalized signed path against the admitted manifest's directory.
[[nodiscard]] Expected<std::string> resolve_listed_url(const DownloadEndpoint& endpoint,
                                                       std::string_view manifest_url,
                                                       std::string_view relative_path);

// Keep the stateless interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class ByteSink {
 public:
  virtual ~ByteSink() = default;
  [[nodiscard]] virtual Expected<Done> write(std::span<const std::byte> bytes) = 0;
};

// Defaults support partial aggregate initialization.
// NOLINTBEGIN(readability-redundant-member-init)
struct HttpRequest {
  std::string url;
  std::optional<std::uint64_t> range_start{};
  std::optional<std::string> if_range{};
};

struct ContentRange {
  std::uint64_t start;
  std::uint64_t end;
  std::uint64_t total;
  friend bool operator==(const ContentRange&, const ContentRange&) = default;
};

struct HttpResponse {
  int status = 0;
  std::optional<ContentRange> content_range{};
  std::optional<std::uint64_t> content_length{};
  std::optional<std::string> etag{};
  std::optional<std::string> last_modified{};
  std::optional<std::string> date{};
  bool framing_valid = true;
};

// NOLINTEND(readability-redundant-member-init)

// A strong ETag, or a strong Last-Modified when no ETag was supplied.
[[nodiscard]] std::optional<std::string> strong_validator(const HttpResponse& response);

using ResponseHead = std::function<Expected<Done>(const HttpResponse&)>;
using Progress = std::function<Expected<Done>()>;

// Keep the stateless interface's implicit copy operations for derived types.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class HttpTransport {
 public:
  virtual ~HttpTransport() = default;
  // on_head runs once for the final response, before any payload reaches sink.
  // Error bodies never reach sink. Let the transport finish reading a 403 to
  // distinguish an identity denial. Success confirms completion of 200/206
  // bodies. Only the final head is needed for 404, 410, and 416.
  [[nodiscard]] virtual Expected<Done> get(const HttpRequest& request, ByteSink& sink,
                                           const ResponseHead& on_head, const Progress& progress,
                                           std::stop_token stop) = 0;
};

struct TlsFiles {
  std::filesystem::path client_cert_file;
  std::filesystem::path client_key_file;
  std::filesystem::path ca_file;
};

inline constexpr std::chrono::seconds kConnectTimeout{30};
inline constexpr std::chrono::seconds kStallTimeout{60};

// HTTPS to the configured endpoint, with peer and hostname verification.
class CurlTransport final : public HttpTransport {
 public:
  [[nodiscard]] static Expected<std::unique_ptr<CurlTransport>> create(
      const TlsFiles& files, const DownloadEndpoint& endpoint);

  CurlTransport(const CurlTransport&) = delete;
  CurlTransport& operator=(const CurlTransport&) = delete;
  CurlTransport(CurlTransport&&) = delete;
  CurlTransport& operator=(CurlTransport&&) = delete;
  ~CurlTransport() override;

  [[nodiscard]] Expected<Done> get(const HttpRequest& request, ByteSink& sink,
                                   const ResponseHead& on_head, const Progress& progress,
                                   std::stop_token stop) override;

 private:
  struct Impl;
  explicit CurlTransport(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace phm::runtime::download
