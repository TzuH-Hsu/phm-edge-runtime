// SPDX-License-Identifier: Apache-2.0
#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "phm/runtime/download/http_transport.hpp"

namespace phm::runtime::download {
namespace {

constexpr std::string_view kRoot = "/api/edge/v1/files/";

TEST(DownloadEndpointTest, AdmitsAbsoluteAndSiteRelativeUrlsWithEquivalentPorts) {
  const auto endpoint = DownloadEndpoint::create("https://updates.example.com", kRoot);
  ASSERT_TRUE(endpoint);
  const auto relative = endpoint.value().admit("/api/edge/v1/files/example/bundle?token=x");
  ASSERT_TRUE(relative);
  EXPECT_EQ(relative.value(),
            "https://updates.example.com/api/edge/v1/files/example/bundle?token=x");
  EXPECT_TRUE(
      endpoint.value().admit("HTTPS://UPDATES.example.com:443/api/edge/v1/files/example/a"));
  EXPECT_FALSE(
      endpoint.value().admit("https://updates.example.com:444/api/edge/v1/files/example/a"));

  const auto alternate = DownloadEndpoint::create("https://updates.example.com:8443", kRoot);
  ASSERT_TRUE(alternate);
  EXPECT_TRUE(alternate.value().admit("https://updates.example.com:8443/api/edge/v1/files/a"));
  EXPECT_FALSE(alternate.value().admit("https://updates.example.com/api/edge/v1/files/a"));
}

TEST(DownloadEndpointTest, ComparesIpv6AddressValues) {
  const auto endpoint = DownloadEndpoint::create("https://[2001:db8::1]", kRoot);
  ASSERT_TRUE(endpoint);
  EXPECT_TRUE(endpoint.value().admit("https://[2001:0DB8:0:0:0:0:0:1]:443/api/edge/v1/files/a"));
  EXPECT_FALSE(endpoint.value().admit("https://[2001:db8::2]/api/edge/v1/files/a"));
}

// GoogleTest assertions expand to several branches each.
// NOLINTBEGIN(readability-function-cognitive-complexity)
TEST(DownloadEndpointTest, RejectsMalformedStartupConfigurationAndNamesItsKey) {
  for (const auto* origin : {"http://updates.example.com", "https://updates.example.com/",
                             "https://x@updates.example.com", "https://updates.example.com:0",
                             "https://updates.example.com#fragment"}) {
    const auto result = DownloadEndpoint::create(origin, kRoot);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::config_invalid);
    EXPECT_NE(result.error().message.find("provisioning.server_url"), std::string::npos);
    EXPECT_EQ(result.error().message.find(origin), std::string::npos);
  }
  for (const auto* path : {"/", "/files", "/files/?a/", "//files/", "/files/../", "/files/%2e/",
                           "/files/%2f/", "/files/%25/"}) {
    const auto result = DownloadEndpoint::create("https://updates.example.com", path);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::config_invalid);
    EXPECT_NE(result.error().message.find("update.download_base_path"), std::string::npos);
  }
}

// NOLINTEND(readability-function-cognitive-complexity)

TEST(DownloadEndpointTest, RejectsDisallowedUrlsBeforeNormalization) {
  const auto endpoint = DownloadEndpoint::create("https://updates.example.com", kRoot);
  ASSERT_TRUE(endpoint);
  for (const auto* url :
       {"/api/edge/v1/files/", "/api/edge/v1/files-next/a", "/api/edge/v1/files//a",
        "api/edge/v1/files/a", "/api/edge/v1/files/x/../a", "/api/edge/v1/files/%2E%2e/a",
        "/api/edge/v1/files/x%252fa", "/api/edge/v1/files/x%2Fa", "/api/edge/v1/files/x%5ca",
        "/api/edge/v1/files/x\\a", "/api/edge/v1/files/x%00a", "/api/edge/v1/files/x%7fa",
        "/api/edge/v1/files/x%2", "/api/edge/v1/files/x#fragment", "/api/edge/v1/files/a?x=%0A",
        "https://else.example.com/api/edge/v1/files/a", "//updates.example.com/api/edge/v1/files/a",
        "https://user:secret@updates.example.com/api/edge/v1/files/a?token=secret"}) {
    const auto result = endpoint.value().admit(url);
    ASSERT_FALSE(result) << url;
    EXPECT_EQ(result.error().code, Errc::invalid_argument);
    EXPECT_EQ(result.error().message.find("secret"), std::string::npos);
  }
}

TEST(DownloadEndpointTest, ResolvesEncodedSegmentsAgainstManifestDirectoryWithoutQuery) {
  const auto endpoint = DownloadEndpoint::create("https://updates.example.com", kRoot);
  ASSERT_TRUE(endpoint);
  const auto result =
      resolve_listed_url(endpoint.value(), "/api/edge/v1/files/example/manifest.json?token=secret",
                         "sub dir/weights#.bin");
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value(),
            "https://updates.example.com/api/edge/v1/files/example/sub%20dir/weights%23.bin");
  EXPECT_FALSE(resolve_listed_url(endpoint.value(), "/api/edge/v1/files/example/manifest.json",
                                  "../weights.bin"));
}

TEST(DownloadTransportTest, RequiresAUsableStrongValidatorForResume) {
  constexpr std::string_view kOldDate = "Wed, 21 Oct 2015 07:28:00 GMT";
  auto response = HttpResponse{
      .etag = "\"release-a\"",
      .last_modified = std::string{kOldDate},
      .date = "Wed, 21 Oct 2015 07:29:00 GMT",
  };
  EXPECT_EQ(strong_validator(response), "\"release-a\"");
  response.etag = "W/\"release-a\"";
  EXPECT_FALSE(strong_validator(response));
  response.etag.reset();
  EXPECT_EQ(strong_validator(response), kOldDate);
  response.date = "Wed, 21 Oct 2015 07:28:59 GMT";
  EXPECT_FALSE(strong_validator(response));
  response.date = "Wed, 21 Oct 2015 07:29:00 GMT";
  response.last_modified = "yesterday";
  EXPECT_FALSE(strong_validator(response));
}

// The loopback server only accepts this test CA and requires the client identity.
class Socket {
 public:
  explicit Socket(int fd = -1) : fd_{fd} {}
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  Socket(Socket&&) = delete;
  Socket& operator=(Socket&&) = delete;
  ~Socket() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  [[nodiscard]] int get() const { return fd_; }

 private:
  int fd_;
};

using Context = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using Session = std::unique_ptr<SSL, decltype(&SSL_free)>;

class DownloadTlsTest : public ::testing::Test {
 protected:
  // GoogleTest assertions expand to several branches each.
  // NOLINTNEXTLINE(readability-function-cognitive-complexity)
  void SetUp() override {
    ASSERT_GE(listener_.get(), 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // The POSIX socket API takes the concrete address through sockaddr.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    auto* address_ptr = reinterpret_cast<sockaddr*>(&address);
    ASSERT_EQ(::bind(listener_.get(), address_ptr, sizeof(address)), 0);
    socklen_t address_size = sizeof(address);
    ASSERT_EQ(::getsockname(listener_.get(), address_ptr, &address_size), 0);
    port_ = ntohs(address.sin_port);
    ASSERT_EQ(::listen(listener_.get(), 4), 0);

    context_.reset(SSL_CTX_new(TLS_server_method()));
    ASSERT_TRUE(context_);
    ASSERT_EQ(SSL_CTX_use_certificate_file(context_.get(), fixture("server.pem").c_str(),
                                           SSL_FILETYPE_PEM),
              1);
    ASSERT_EQ(SSL_CTX_use_PrivateKey_file(context_.get(), fixture("server.key").c_str(),
                                          SSL_FILETYPE_PEM),
              1);
    ASSERT_EQ(SSL_CTX_load_verify_locations(context_.get(), fixture("ca.pem").c_str(), nullptr), 1);
    // OpenSSL requires a session context when resuming authenticated sessions.
    constexpr std::array<unsigned char, 1> kSessionContext{1};
    ASSERT_EQ(SSL_CTX_set_session_id_context(context_.get(), kSessionContext.data(),
                                             kSessionContext.size()),
              1);
    SSL_CTX_set_verify(context_.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
    auto pattern =
        (std::filesystem::temp_directory_path() / "runtime-download-tls-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    dir_ = pattern;
    load_identity("client");
  }

  void TearDown() override {
    stop_server();
    if (!dir_.empty()) {
      std::error_code ignored;
      std::filesystem::remove_all(dir_, ignored);
    }
  }

  static std::filesystem::path fixture(std::string_view name) {
    return std::filesystem::path{PHM_TEST_DOWNLOAD_TLS_DIR} / name;
  }

  void load_identity(std::string_view name) const {
    std::filesystem::copy_file(fixture(std::string{name} + ".pem"), dir_ / "replacement.pem",
                               std::filesystem::copy_options::overwrite_existing);
    std::filesystem::rename(dir_ / "replacement.pem", dir_ / "client.pem");
    std::filesystem::copy_file(fixture(std::string{name} + ".key"), dir_ / "replacement.key",
                               std::filesystem::copy_options::overwrite_existing);
    std::filesystem::rename(dir_ / "replacement.key", dir_ / "client.key");
  }

  [[nodiscard]] Expected<std::unique_ptr<CurlTransport>> transport() const {
    const auto endpoint = DownloadEndpoint::create(origin("localhost", port_), kRoot);
    if (!endpoint) {
      return Unexpected<Error>{endpoint.error()};
    }
    return CurlTransport::create({.client_cert_file = dir_ / "client.pem",
                                  .client_key_file = dir_ / "client.key",
                                  .ca_file = fixture("ca.pem")},
                                 endpoint.value());
  }

  static std::string origin(std::string_view host, unsigned port) {
    return "https://" + std::string{host} + ":" + std::to_string(port);
  }

  void start_server(std::vector<std::string> responses) {
    worker_ = std::jthread{[this, responses = std::move(responses)](const std::stop_token& stop) {
      sigset_t blocked{};
      sigemptyset(&blocked);
      sigaddset(&blocked, SIGPIPE);
      pthread_sigmask(SIG_BLOCK, &blocked, nullptr);
      while (!stop.stop_requested()) {
        pollfd descriptor{.fd = listener_.get(), .events = POLLIN, .revents = 0};
        if (::poll(&descriptor, 1, 20) > 0) {
          serve_once(responses);
        }
      }
    }};
  }

  void stop_server() {
    if (worker_.joinable()) {
      worker_.request_stop();
      worker_.join();
    }
  }

  [[nodiscard]] unsigned port() const { return port_; }
  [[nodiscard]] unsigned connections() const { return connections_.load(); }
  [[nodiscard]] const std::vector<std::string>& requests() const { return requests_; }
  [[nodiscard]] const std::vector<std::uint64_t>& identities() const { return identities_; }

 private:
  void serve_once(const std::vector<std::string>& responses) {
    const Socket peer{::accept(listener_.get(), nullptr, nullptr)};
    if (peer.get() < 0) {
      return;
    }
    ++connections_;
    const timeval timeout{.tv_sec = 2, .tv_usec = 0};
    if (::setsockopt(peer.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        ::setsockopt(peer.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0) {
      return;
    }
#ifdef SO_NOSIGPIPE
    constexpr int ignore_sigpipe = 1;
    ::setsockopt(peer.get(), SOL_SOCKET, SO_NOSIGPIPE, &ignore_sigpipe, sizeof(ignore_sigpipe));
#endif
    const Session session{SSL_new(context_.get()), SSL_free};
    if (!session || SSL_set_fd(session.get(), peer.get()) != 1 || SSL_accept(session.get()) != 1) {
      return;
    }
    const std::unique_ptr<X509, decltype(&X509_free)> cert{SSL_get1_peer_certificate(session.get()),
                                                           X509_free};
    std::uint64_t serial = 0;
    if (!cert || ASN1_INTEGER_get_uint64(&serial, X509_get0_serialNumber(cert.get())) != 1) {
      return;
    }
    std::string request;
    std::array<char, 4096> block{};
    while (request.find("\r\n\r\n") == std::string::npos && request.size() < block.size()) {
      std::size_t count = 0;
      if (SSL_read_ex(session.get(), block.data(), block.size(), &count) != 1) {
        return;
      }
      request.append(block.data(), count);
    }
    const auto index = requests_.size();
    requests_.push_back(std::move(request));
    identities_.push_back(serial);
    if (index < responses.size()) {
      std::size_t count = 0;
      const auto& response = responses.at(index);
      SSL_write_ex(session.get(), response.data(), response.size(), &count);
    }
    SSL_shutdown(session.get());
  }

  Socket listener_{::socket(AF_INET, SOCK_STREAM, 0)};
  Context context_{nullptr, SSL_CTX_free};
  std::filesystem::path dir_;
  unsigned port_ = 0;
  std::atomic<unsigned> connections_{0};
  std::vector<std::string> requests_;
  std::vector<std::uint64_t> identities_;
  std::jthread worker_;
};

class RecordingSink final : public ByteSink {
 public:
  explicit RecordingSink(const unsigned& heads) : heads_{heads} {}
  Expected<Done> write(std::span<const std::byte> bytes) override {
    EXPECT_EQ(heads_.get(), 1U);
    for (const auto byte : bytes) {
      body_ += std::to_integer<char>(byte);
    }
    return Done{};
  }
  [[nodiscard]] const std::string& body() const { return body_; }

 private:
  std::reference_wrapper<const unsigned> heads_;
  std::string body_;
};

std::string response(std::string_view status, std::string_view body,
                     std::string_view headers = "") {
  return "HTTP/1.1 " + std::string{status} + "\r\nContent-Length: " + std::to_string(body.size()) +
         "\r\nConnection: close\r\n" + std::string{headers} + "\r\n" + std::string{body};
}

// GoogleTest assertions expand to several branches each.
// NOLINTBEGIN(readability-function-cognitive-complexity)
TEST_F(DownloadTlsTest, RejectsUnapprovedOriginAndPortWithoutConnecting) {
  const auto client = transport();
  ASSERT_TRUE(client);
  const unsigned heads = 0;
  RecordingSink sink{heads};
  const auto head = [](const HttpResponse&) -> Expected<Done> {
    ADD_FAILURE() << "unexpected response head";
    return Done{};
  };
  const auto progress = []() -> Expected<Done> { return Done{}; };
  start_server({});
  for (const auto& url :
       {origin("127.0.0.1", port()) + "/api/edge/v1/files/a",
        origin("localhost", port() == 65535 ? port() - 1 : port() + 1) + "/api/edge/v1/files/a"}) {
    const auto result = client.value()->get({.url = url}, sink, head, progress, {});
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::invalid_argument);
  }
  stop_server();
  EXPECT_EQ(connections(), 0U);
  EXPECT_TRUE(requests().empty());
}

TEST_F(DownloadTlsTest, DoesNotFollowRedirectOrSendItsBodyToTheSink) {
  const auto client = transport();
  ASSERT_TRUE(client);
  unsigned heads = 0;
  RecordingSink sink{heads};
  const auto head = [&heads](const HttpResponse& headers) -> Expected<Done> {
    ++heads;
    EXPECT_EQ(headers.status, 302);
    return Done{};
  };
  const auto progress = []() -> Expected<Done> { return Done{}; };
  start_server({response("302 Found", "ignored", "Location: /api/edge/v1/files/b\r\n")});
  const auto result =
      client.value()->get({.url = "/api/edge/v1/files/a"}, sink, head, progress, {});
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Errc::network_failed);
  EXPECT_EQ(heads, 1U);
  EXPECT_TRUE(sink.body().empty());
  stop_server();
  EXPECT_EQ(connections(), 1U);
  EXPECT_EQ(requests().size(), 1U);
}

TEST_F(DownloadTlsTest, DeliversFinalHeadBeforePayloadAndSendsTheRangeValidator) {
  const auto client = transport();
  ASSERT_TRUE(client);
  unsigned heads = 0;
  RecordingSink sink{heads};
  const auto head = [&heads](const HttpResponse& headers) -> Expected<Done> {
    ++heads;
    EXPECT_EQ(headers.status, 206);
    EXPECT_EQ(headers.content_range, (ContentRange{3, 5, 6}));
    EXPECT_EQ(headers.content_length, 3U);
    EXPECT_EQ(headers.etag, "\"new\"");
    return Done{};
  };
  const auto progress = []() -> Expected<Done> { return Done{}; };
  start_server(
      {"HTTP/1.1 103 Early Hints\r\nETag: \"ignored\"\r\n\r\n" +
       response("206 Partial Content", "def", "Content-Range: bytes 3-5/6\r\nETag: \"new\"\r\n")});
  const auto result =
      client.value()->get({.url = "/api/edge/v1/files/a", .range_start = 3, .if_range = "\"old\""},
                          sink, head, progress, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(heads, 1U);
  EXPECT_EQ(sink.body(), "def");
  stop_server();
  ASSERT_EQ(requests().size(), 1U);
  EXPECT_NE(requests().front().find("Range: bytes=3-\r\n"), std::string::npos);
  EXPECT_NE(requests().front().find("If-Range: \"old\"\r\n"), std::string::npos);
  EXPECT_NE(requests().front().find("Accept-Encoding: identity\r\n"), std::string::npos);
}

TEST_F(DownloadTlsTest, DistinguishesIdentityDenialFromAnOrdinaryForbiddenResponse) {
  const auto client = transport();
  ASSERT_TRUE(client);
  unsigned heads = 0;
  RecordingSink sink{heads};
  const auto head = [&heads](const HttpResponse& headers) -> Expected<Done> {
    ++heads;
    EXPECT_EQ(headers.status, 403);
    return Done{};
  };
  const auto progress = []() -> Expected<Done> { return Done{}; };
  start_server({response("403 Forbidden", R"({"error":{"code":"edge_not_active"}})"),
                response("403 Forbidden", R"({"error":{"code":"different"}})")});
  const auto denial =
      client.value()->get({.url = "/api/edge/v1/files/a"}, sink, head, progress, {});
  ASSERT_FALSE(denial);
  EXPECT_EQ(denial.error().code, Errc::edge_not_active);
  const auto other = client.value()->get({.url = "/api/edge/v1/files/a"}, sink, head, progress, {});
  ASSERT_FALSE(other);
  EXPECT_EQ(other.error().code, Errc::network_failed);
  EXPECT_EQ(heads, 2U) << other.error().message;
  EXPECT_TRUE(sink.body().empty());
}

TEST_F(DownloadTlsTest, ReloadsRenewedClientIdentityAndDeliversEmptyHeads) {
  const auto client = transport();
  ASSERT_TRUE(client);
  unsigned heads = 0;
  RecordingSink sink{heads};
  const auto head = [&heads](const HttpResponse& headers) -> Expected<Done> {
    ++heads;
    EXPECT_EQ(headers.status, 200);
    EXPECT_EQ(headers.content_length, 0U);
    return Done{};
  };
  const auto progress = []() -> Expected<Done> { return Done{}; };
  start_server({response("200 OK", ""), response("200 OK", "")});
  const auto first = client.value()->get({.url = "/api/edge/v1/files/a"}, sink, head, progress, {});
  ASSERT_TRUE(first) << first.error().message;
  load_identity("renewed");
  const auto second =
      client.value()->get({.url = "/api/edge/v1/files/a"}, sink, head, progress, {});
  ASSERT_TRUE(second) << second.error().message;
  EXPECT_EQ(heads, 2U);
  EXPECT_TRUE(sink.body().empty());
  stop_server();
  EXPECT_EQ(identities(), (std::vector<std::uint64_t>{2, 3}));
}
TEST_F(DownloadTlsTest, CompletesAnAdmittedRangeRejectionWithoutReadingItsBody) {
  const auto client = transport();
  ASSERT_TRUE(client);
  unsigned heads = 0;
  RecordingSink sink{heads};
  const auto head = [&heads](const HttpResponse& headers) -> Expected<Done> {
    ++heads;
    EXPECT_EQ(headers.status, 416);
    return Done{};
  };
  start_server({"HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 10\r\n\r\n"});
  const auto result = client.value()->get(
      {.url = "/api/edge/v1/files/a", .range_start = 3, .if_range = "\"old\""}, sink, head, {}, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(heads, 1U);
  EXPECT_TRUE(sink.body().empty());
}

TEST_F(DownloadTlsTest, RejectsMultipartRangeEvenWithAnOtherwiseCoherentContentRange) {
  const auto client = transport();
  ASSERT_TRUE(client);
  unsigned heads = 0;
  RecordingSink sink{heads};
  const auto head = [&heads](const HttpResponse& headers) -> Expected<Done> {
    ++heads;
    EXPECT_EQ(headers.status, 206);
    EXPECT_FALSE(headers.framing_valid);
    return Done{};
  };
  start_server({response("206 Partial Content", "def",
                         "Content-Range: bytes 3-5/6\r\n"
                         "Content-Type: Multipart/ByteRanges; boundary=example\r\n")});
  const auto result = client.value()->get(
      {.url = "/api/edge/v1/files/a", .range_start = 3, .if_range = "\"old\""}, sink, head, {}, {});
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Errc::network_failed);
  EXPECT_EQ(heads, 1U);
  EXPECT_TRUE(sink.body().empty());
}
TEST_F(DownloadTlsTest, RejectsMalformedContentRangeOnFullResponseBeforeBody) {
  const auto client = transport();
  ASSERT_TRUE(client);
  unsigned heads = 0;
  RecordingSink sink{heads};
  const auto head = [&heads](const HttpResponse& headers) -> Expected<Done> {
    ++heads;
    EXPECT_EQ(headers.status, 200);
    EXPECT_FALSE(headers.framing_valid);
    return Done{};
  };
  start_server({response("200 OK", "full", "Content-Range: malformed\r\n")});
  const auto result = client.value()->get({.url = "/api/edge/v1/files/a"}, sink, head, {}, {});
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Errc::network_failed);
  EXPECT_EQ(heads, 1U);
  EXPECT_TRUE(sink.body().empty());
}
// NOLINTEND(readability-function-cognitive-complexity)

}  // namespace
}  // namespace phm::runtime::download
