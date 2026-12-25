// SPDX-License-Identifier: Apache-2.0
#include <curl/curl.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <ctime>
#include <exception>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>

#include "phm/runtime/download/http_transport.hpp"

namespace phm::runtime::download {
namespace {

using Url = std::unique_ptr<CURLU, decltype(&curl_url_cleanup)>;
using Easy = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using Headers = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;

constexpr std::string_view kHttps = "https://";
constexpr auto kUrlFlags = CURLU_PATH_AS_IS | CURLU_DISALLOW_USER;
constexpr std::size_t kDenialBodyLimit = 8192;

bool curl_ready() {
  static const auto ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
  return ready;
}

char lower_ascii(char character) {
  return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a')
                                              : character;
}

bool equal_ascii_case(std::string_view left, std::string_view right) {
  return std::ranges::equal(left, right, {}, lower_ascii, lower_ascii);
}

bool unreserved(char character) {
  constexpr std::string_view kSafe =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
  return kSafe.find(character) != std::string_view::npos;
}

bool pchar(char character) {
  return unreserved(character) ||
         std::string_view{"!$&'()*+,;=:@"}.find(character) != std::string_view::npos;
}

bool control(char character) {
  const auto value = static_cast<unsigned char>(character);
  return value < 0x20 || value == 0x7f;
}

int hex_digit(char character) {
  constexpr std::string_view kHex = "0123456789abcdef";
  const auto digit = kHex.find(lower_ascii(character));
  return digit == std::string_view::npos ? -1 : static_cast<int>(digit);
}

std::optional<char> decode_escape(std::string_view text) {
  if (text.size() < 2) {
    return std::nullopt;
  }
  const auto high = hex_digit(text.front());
  text.remove_prefix(1);
  const auto low = hex_digit(text.front());
  if (high < 0 || low < 0) {
    return std::nullopt;
  }
  return static_cast<char>((16 * high) + low);
}

enum class UriComponent : std::uint8_t { base_segment, path_segment, query };

std::optional<char> consume_character(std::string_view& text, UriComponent kind) {
  const auto first = text.front();
  text.remove_prefix(1);
  if (first == '%') {
    const auto decoded = decode_escape(text);
    if (!decoded || control(*decoded) || *decoded == '\\') {
      return std::nullopt;
    }
    if (kind != UriComponent::query && (*decoded == '/' || *decoded == '.')) {
      return std::nullopt;
    }
    if (kind == UriComponent::base_segment &&
        std::string_view{"%?#"}.find(*decoded) != std::string_view::npos) {
      return std::nullopt;
    }
    text.remove_prefix(2);
    return decoded;
  }
  const bool query_extra = kind == UriComponent::query && (first == '/' || first == '?');
  if (pchar(first) || query_extra) {
    return first;
  }
  return std::nullopt;
}

bool contains_escape(std::string_view text) {
  for (auto offset = text.find('%'); offset != std::string_view::npos;
       offset = text.find('%', offset + 1)) {
    if (decode_escape(text.substr(offset + 1))) {
      return true;
    }
  }
  return false;
}

std::optional<std::string> decode_component(std::string_view component, UriComponent kind) {
  std::string decoded;
  while (!component.empty()) {
    const auto character = consume_character(component, kind);
    if (!character) {
      return std::nullopt;
    }
    decoded.push_back(*character);
  }
  if (kind != UriComponent::query &&
      (decoded.empty() || decoded == "." || decoded == ".." || contains_escape(decoded))) {
    return std::nullopt;
  }
  return decoded;
}

std::optional<std::string> decode_path(std::string_view path, UriComponent kind) {
  if (!path.starts_with('/')) {
    return std::nullopt;
  }
  path.remove_prefix(1);
  std::string decoded = "/";
  while (!path.empty()) {
    const auto slash = path.find('/');
    const auto segment = decode_component(path.substr(0, slash), kind);
    if (!segment) {
      return std::nullopt;
    }
    decoded += *segment;
    if (slash == std::string_view::npos) {
      break;
    }
    decoded += '/';
    path.remove_prefix(slash + 1);
  }
  return decoded;
}

bool is_https(std::string_view url) {
  return equal_ascii_case(url.substr(0, kHttps.size()), kHttps);
}

bool valid_authority_text(std::string_view authority) {
  return !authority.empty() && !authority.ends_with(':') &&
         std::ranges::all_of(authority, [](char character) {
           return (unreserved(character) && character != '~' && character != '_') ||
                  std::string_view{":[]"}.find(character) != std::string_view::npos;
         });
}

Url parse_url(const std::string& value) {
  Url result{curl_url(), curl_url_cleanup};
  if (result && curl_url_set(result.get(), CURLUPART_URL, value.c_str(), kUrlFlags) != CURLUE_OK) {
    result.reset();
  }
  return result;
}

std::optional<std::string> url_part(const Url& url, CURLUPart part, unsigned flags = 0) {
  char* value = nullptr;
  if (curl_url_get(url.get(), part, &value, flags) != CURLUE_OK) {
    return std::nullopt;
  }
  const std::unique_ptr<char, decltype(&curl_free)> owned{value, curl_free};
  return std::string{owned.get()};
}

struct HostAndPort {
  std::string host;
  std::string port;
};

std::optional<HostAndPort> read_authority(const Url& url) {
  const auto host = url_part(url, CURLUPART_HOST);
  const auto port = url_part(url, CURLUPART_PORT, CURLU_DEFAULT_PORT);
  if (!host || !port || *port == "0") {
    return std::nullopt;
  }
  std::string normalized = *host;
  std::ranges::transform(normalized, normalized.begin(), lower_ascii);
  return HostAndPort{.host = std::move(normalized), .port = *port};
}

std::optional<HostAndPort> parse_origin(std::string_view origin) {
  if (!is_https(origin) || !valid_authority_text(origin.substr(kHttps.size()))) {
    return std::nullopt;
  }
  const auto url = parse_url(std::string{origin});
  return url ? read_authority(url) : std::nullopt;
}

std::string absolute_url(std::string_view origin, std::string_view url) {
  return url.starts_with('/') && !url.starts_with("//") ? std::string{origin}.append(url)
                                                        : std::string{url};
}

std::optional<std::string> checked_path(std::string_view url) {
  if (!is_https(url) || url.find('#') != std::string_view::npos) {
    return std::nullopt;
  }
  const auto slash = url.find('/', kHttps.size());
  if (slash == std::string_view::npos ||
      !valid_authority_text(url.substr(kHttps.size(), slash - kHttps.size()))) {
    return std::nullopt;
  }
  const auto query = url.find('?', slash);
  if (query != std::string_view::npos &&
      !decode_component(url.substr(query + 1), UriComponent::query)) {
    return std::nullopt;
  }
  return decode_path(url.substr(slash, query - slash), UriComponent::path_segment);
}

std::optional<std::string> encode_relative_path(std::string_view path) {
  constexpr std::string_view kHex = "0123456789ABCDEF";
  std::string encoded;
  while (!path.empty()) {
    const auto slash = path.find('/');
    const auto segment = path.substr(0, slash);
    if (segment.empty() || segment == "." || segment == ".." ||
        std::ranges::any_of(segment, control) || segment.find('\\') != std::string_view::npos) {
      return std::nullopt;
    }
    for (const auto character : segment) {
      const auto byte = static_cast<unsigned char>(character);
      if (unreserved(character)) {
        encoded += character;
      } else {
        encoded += '%';
        encoded += kHex.at(byte >> 4U);
        encoded += kHex.at(byte & 0x0fU);
      }
    }
    if (slash == std::string_view::npos) {
      return encoded;
    }
    encoded += '/';
    path.remove_prefix(slash + 1);
  }
  return std::nullopt;
}

Unexpected<Error> invalid_url() {
  return make_error(Errc::invalid_argument, "download URL is outside the configured policy");
}

bool is_strong_etag(std::string_view text) {
  if (text.size() < 2 || !text.starts_with('"') || !text.ends_with('"')) {
    return false;
  }
  text.remove_prefix(1);
  text.remove_suffix(1);
  return std::ranges::all_of(text, [](char character) {
    return character != '"' && character != ' ' && !control(character);
  });
}

std::optional<std::time_t> parse_http_date(const std::string& value) {
  // All three HTTP-date forms, without curl_getdate's non-HTTP extensions.
  static const std::regex syntax{
      R"(^([A-Z][a-z]{2}, [0-9]{2} [A-Z][a-z]{2} [0-9]{4} [0-9]{2}:[0-9]{2}:[0-9]{2} GMT|[A-Z][a-z]+, [0-9]{2}-[A-Z][a-z]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2} GMT|[A-Z][a-z]{2} [A-Z][a-z]{2} [ 0-9][0-9] [0-9]{2}:[0-9]{2}:[0-9]{2} [0-9]{4})$)"};
  if (value.size() > 40 || !std::regex_match(value, syntax)) {
    return std::nullopt;
  }
  const auto parsed = curl_getdate(value.c_str(), nullptr);
  return parsed == std::time_t{-1} ? std::nullopt : std::optional{parsed};
}

bool is_strong_date(const std::optional<std::string>& modified,
                    const std::optional<std::string>& date) {
  if (!modified || !date) {
    return false;
  }
  const auto last_modified = parse_http_date(*modified);
  const auto response_date = parse_http_date(*date);
  return last_modified && response_date && std::difftime(*response_date, *last_modified) >= 60.0;
}

std::optional<std::uint64_t> parse_number(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  std::uint64_t number = 0;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const auto* end = text.data() + text.size();
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
  const auto parsed = std::from_chars(text.data(), end, number);
  return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional{number} : std::nullopt;
}

std::optional<ContentRange> parse_range(std::string_view text) {
  if (!equal_ascii_case(text.substr(0, 6), "bytes ")) {
    return std::nullopt;
  }
  text.remove_prefix(6);
  const auto dash = text.find('-');
  const auto slash = text.find('/');
  if (dash == std::string_view::npos || slash == std::string_view::npos || dash >= slash) {
    return std::nullopt;
  }
  const auto start = parse_number(text.substr(0, dash));
  const auto end = parse_number(text.substr(dash + 1, slash - dash - 1));
  const auto total = parse_number(text.substr(slash + 1));
  if (!start || !end || !total || *start > *end || *end >= *total) {
    return std::nullopt;
  }
  return ContentRange{.start = *start, .end = *end, .total = *total};
}

std::string_view trim_header(std::string_view value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) {
    return {};
  }
  return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

int read_status(std::string_view line) {
  const auto space = line.find(' ');
  if (space == std::string_view::npos) {
    return 0;
  }
  const auto status = parse_number(line.substr(space + 1, 3));
  return status && *status >= 100 && *status < 600 ? static_cast<int>(*status) : 0;
}

bool deny_body(std::string_view body) {
  const auto parsed = nlohmann::json::parse(body, nullptr, false);
  if (!parsed.is_object()) {
    return false;
  }
  const auto error = parsed.find("error");
  if (error == parsed.end() || !error->is_object()) {
    return false;
  }
  const auto code = error->find("code");
  return code != error->end() && *code == "edge_not_active";
}

void set_unique_header(std::optional<std::string>& field, std::string_view value) {
  field = field ? std::string{} : std::string{value};
}

bool is_payload_status(int status) { return status == 200 || status == 206; }

bool is_admitted_status(int status) {
  return is_payload_status(status) || status == 404 || status == 410 || status == 416;
}

class Exchange {
 public:
  Exchange(ByteSink& sink, const ResponseHead& on_head, const Progress& progress,
           std::stop_token stop)
      : sink_{sink}, on_head_{on_head}, progress_{progress}, stop_{std::move(stop)} {}

  bool header(std::string_view line) {
    if (head_delivered_) {
      return true;  // HTTP trailers cannot change the admitted head.
    }
    if (line.starts_with("HTTP/")) {
      response_.status = read_status(line);
      return true;
    }
    if (response_.status < 200) {
      return true;  // Ignore both interim headers and their terminating blank line.
    }
    if (line == "\r\n" || line == "\n") {
      return deliver_head();
    }
    collect_header(line);
    return true;
  }

  bool body(std::span<const char> input) {
    if (!head_delivered_) {
      return false;
    }
    if (is_payload_status(response_.status)) {
      return remember(sink_.get().write(std::as_bytes(input)));
    }
    if (input.size() > kDenialBodyLimit - denial_body_.size()) {
      return false;
    }
    denial_body_.append(input.data(), input.size());
    return true;
  }

  bool check_progress() {
    if (stop_.stop_requested()) {
      return remember(make_error(Errc::busy, "download was cancelled"));
    }
    const auto& callback = progress_.get();
    return callback ? remember(callback()) : true;
  }

  void capture_exception() noexcept { exception_ = std::current_exception(); }

  [[nodiscard]] Expected<Done> finish(CURLcode code) const {
    if (exception_) {
      try {
        std::rethrow_exception(exception_);
      } catch (const std::bad_alloc&) {
        throw;
      } catch (...) {
        return make_error(Errc::io_failed, "download callback failed");
      }
    }
    if (response_.status == 403 && code == CURLE_OK && deny_body(denial_body_)) {
      return make_error(Errc::edge_not_active, "download denied for device identity");
    }
    if (failure_) {
      return Unexpected<Error>{*failure_};
    }
    if (code != CURLE_OK && !ignored_body_) {
      return make_error(Errc::network_failed, curl_easy_strerror(code));
    }
    if (!head_delivered_ || !is_admitted_status(response_.status)) {
      return make_error(Errc::network_failed, "unexpected download response status");
    }
    return Done{};
  }

 private:
  void collect_header(std::string_view line) {
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) {
      return;
    }
    const auto key = line.substr(0, colon);
    const auto value = trim_header(line.substr(colon + 1));
    if (equal_ascii_case(key, "Content-Length")) {
      response_.content_length = response_.content_length ? std::nullopt : parse_number(value);
      response_.framing_valid = response_.framing_valid && response_.content_length.has_value();
    } else if (equal_ascii_case(key, "Content-Range")) {
      response_.content_range = range_seen_ ? std::nullopt : parse_range(value);
      range_seen_ = true;
    } else if (equal_ascii_case(key, "Content-Encoding")) {
      response_.framing_valid = response_.framing_valid && equal_ascii_case(value, "identity");
    } else if (response_.status == 206 && equal_ascii_case(key, "Content-Type") &&
               equal_ascii_case(trim_header(value.substr(0, value.find(';'))),
                                "multipart/byteranges")) {
      response_.framing_valid = false;
    } else if (equal_ascii_case(key, "Transfer-Encoding")) {
      transfer_encoding_seen_ = true;
    } else if (equal_ascii_case(key, "ETag")) {
      set_unique_header(response_.etag, value);
    } else if (equal_ascii_case(key, "Last-Modified")) {
      set_unique_header(response_.last_modified, value);
    } else if (equal_ascii_case(key, "Date")) {
      set_unique_header(response_.date, value);
    }
  }

  bool deliver_head() {
    head_delivered_ = true;
    if ((transfer_encoding_seen_ && response_.content_length) ||
        (range_seen_ &&
         (response_.status == 200 || (response_.status == 206 && !response_.content_range)))) {
      response_.framing_valid = false;
    }
    if (!remember(on_head_.get()(response_))) {
      return false;
    }
    if (is_payload_status(response_.status) && !response_.framing_valid) {
      return remember(make_error(Errc::network_failed, "invalid response framing"));
    }
    // The final status is sufficient for every error except 403. Do not
    // wait for an unrelated body or let its framing affect 416 fallback.
    ignored_body_ = !is_payload_status(response_.status) && response_.status != 403;
    return !ignored_body_;
  }

  bool remember(const Expected<Done>& result) {
    if (!result && !failure_) {
      failure_ = result.error();
    }
    return !failure_.has_value();
  }

  std::reference_wrapper<ByteSink> sink_;
  std::reference_wrapper<const ResponseHead> on_head_;
  std::reference_wrapper<const Progress> progress_;
  std::stop_token stop_;
  HttpResponse response_;
  std::optional<Error> failure_;
  std::exception_ptr exception_;
  bool head_delivered_ = false;
  bool range_seen_ = false;
  bool ignored_body_ = false;
  bool transfer_encoding_seen_ = false;
  std::string denial_body_;
};

size_t read_header(char* data, size_t size, size_t count, void* user) noexcept {
  auto& exchange = *static_cast<Exchange*>(user);
  try {
    const auto length = size * count;
    return exchange.header(std::string_view{data, length}) ? length : 0;
  } catch (...) {
    exchange.capture_exception();
    return 0;
  }
}

size_t read_body(char* data, size_t size, size_t count, void* user) noexcept {
  auto& exchange = *static_cast<Exchange*>(user);
  try {
    const auto length = size * count;
    return exchange.body(std::span<const char>{data, length}) ? length : 0;
  } catch (...) {
    exchange.capture_exception();
    return 0;
  }
}

int progress_callback(void* user, curl_off_t /*download_total*/, curl_off_t /*downloaded*/,
                      curl_off_t /*upload_total*/, curl_off_t /*uploaded*/) noexcept {
  auto& exchange = *static_cast<Exchange*>(user);
  try {
    return exchange.check_progress() ? 0 : 1;
  } catch (...) {
    exchange.capture_exception();
    return 1;
  }
}

struct FileStamp {
  dev_t device;
  ino_t inode;
  off_t size;
  std::time_t modified_seconds;
  long modified_nanoseconds;
  friend bool operator==(const FileStamp&, const FileStamp&) = default;
};

std::optional<FileStamp> stamp(const std::filesystem::path& path) {
  struct stat info{};
  if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
    return std::nullopt;
  }
#ifdef __APPLE__
  const auto modified = info.st_mtimespec;
#else
  const auto modified = info.st_mtim;
#endif
  return FileStamp{.device = info.st_dev,
                   .inode = info.st_ino,
                   .size = info.st_size,
                   .modified_seconds = modified.tv_sec,
                   .modified_nanoseconds = modified.tv_nsec};
}

using TlsStamps = std::array<std::optional<FileStamp>, 3>;

TlsStamps tls_stamps(const TlsFiles& files) {
  return {stamp(files.client_cert_file), stamp(files.client_key_file), stamp(files.ca_file)};
}

bool files_present(const TlsStamps& stamps) {
  return std::ranges::all_of(stamps, [](const auto& file) { return file.has_value(); });
}

bool set_static_options(CURL* handle, const TlsFiles& files) {
#if LIBCURL_VERSION_NUM >= 0x075500
  const auto protocol = curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, "https");
#else
  const auto protocol =
      curl_easy_setopt(handle, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
  const auto capath = curl_easy_setopt(handle, CURLOPT_CAPATH, static_cast<char*>(nullptr));
  return protocol == CURLE_OK && (capath == CURLE_OK || capath == CURLE_NOT_BUILT_IN) &&
         curl_easy_setopt(handle, CURLOPT_PATH_AS_IS, 1L) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_HTTPGET, 1L) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_PROXY, "") == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_HTTP_CONTENT_DECODING, 0L) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_ACCEPT_ENCODING, "identity") == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, 2L) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_SSLCERTTYPE, "PEM") == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_SSLKEYTYPE, "PEM") == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_SSLCERT, files.client_cert_file.c_str()) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_SSLKEY, files.client_key_file.c_str()) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_CAINFO, files.ca_file.c_str()) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT,
                          static_cast<long>(kConnectTimeout.count())) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME,
                          static_cast<long>(kStallTimeout.count())) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1L) == CURLE_OK;
}

bool set_callbacks(CURL* handle, Exchange& exchange) {
  return curl_easy_setopt(handle, CURLOPT_HEADERFUNCTION, read_header) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_HEADERDATA, &exchange) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, read_body) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_WRITEDATA, &exchange) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, progress_callback) == CURLE_OK &&
         curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &exchange) == CURLE_OK;
}

bool valid_range_request(const HttpRequest& request) {
  if (!request.range_start) {
    return !request.if_range;
  }
  if (!request.if_range || *request.range_start == 0) {
    return false;
  }
  return is_strong_etag(*request.if_range) || parse_http_date(*request.if_range).has_value();
}

}  // namespace

DownloadEndpoint::DownloadEndpoint(std::string origin, std::string host, std::string port,
                                   std::string base_path)
    : origin_{std::move(origin)},
      host_{std::move(host)},
      port_{std::move(port)},
      base_path_{std::move(base_path)} {}

Expected<DownloadEndpoint> DownloadEndpoint::create(std::string_view origin,
                                                    std::string_view base_path) {
  if (!curl_ready()) {
    return make_error(Errc::config_invalid, "cannot initialize download URL parser");
  }
  const auto authority = parse_origin(origin);
  if (!authority) {
    return make_error(Errc::config_invalid, "invalid provisioning.server_url");
  }
  const auto path = decode_path(base_path, UriComponent::base_segment);
  if (!path || path->size() < 3 || !path->ends_with('/')) {
    return make_error(Errc::config_invalid, "invalid update.download_base_path");
  }
  auto canonical = std::string{kHttps} + authority->host;
  if (authority->port != "443") {
    canonical += ":" + authority->port;
  }
  return DownloadEndpoint{std::move(canonical), authority->host, authority->port, *path};
}

Expected<std::string> DownloadEndpoint::admit(std::string_view url) const {
  const auto absolute = absolute_url(origin_, url);
  const auto decoded = checked_path(absolute);
  if (!decoded || !decoded->starts_with(base_path_) || *decoded == base_path_) {
    return invalid_url();
  }
  const auto parsed = parse_url(absolute);
  if (!parsed) {
    return invalid_url();
  }
  const auto authority = read_authority(parsed);
  if (!authority || authority->host != host_ || authority->port != port_) {
    return invalid_url();
  }
  const auto canonical = url_part(parsed, CURLUPART_URL);
  if (!canonical || checked_path(*canonical) != decoded) {
    return invalid_url();
  }
  return *canonical;
}

Expected<std::string> resolve_listed_url(const DownloadEndpoint& endpoint,
                                         std::string_view manifest_url,
                                         std::string_view relative_path) {
  const auto base = endpoint.admit(manifest_url);
  if (!base) {
    return Unexpected<Error>{base.error()};
  }
  const auto encoded = encode_relative_path(relative_path);
  if (!encoded) {
    return invalid_url();
  }
  const auto without_query = std::string_view{base.value()}.substr(0, base.value().find('?'));
  const auto directory = without_query.substr(0, without_query.rfind('/') + 1);
  return endpoint.admit(std::string{directory} + *encoded);
}

std::optional<std::string> strong_validator(const HttpResponse& response) {
  if (response.etag) {
    return is_strong_etag(*response.etag) ? response.etag : std::nullopt;
  }
  return is_strong_date(response.last_modified, response.date) ? response.last_modified
                                                               : std::nullopt;
}

struct CurlTransport::Impl {
  Impl(TlsFiles credentials, DownloadEndpoint policy, TlsStamps initial)
      : files{std::move(credentials)}, endpoint{std::move(policy)}, stamps{initial} {}

  [[nodiscard]] Expected<Done> refresh() {
    const auto current = tls_stamps(files);
    if (!files_present(current)) {
      handle.reset();
      return make_error(Errc::network_failed, "download TLS files are unavailable");
    }
    if (!handle || current != stamps) {
      handle.reset(curl_easy_init());
      if (!handle || !set_static_options(handle.get(), files)) {
        handle.reset();
        return make_error(Errc::network_failed, "cannot initialize download TLS connection");
      }
      stamps = current;
    }
    return Done{};
  }

 private:
  friend class CurlTransport;

  TlsFiles files;
  DownloadEndpoint endpoint;
  TlsStamps stamps;
  Easy handle{nullptr, curl_easy_cleanup};
};

CurlTransport::CurlTransport(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
CurlTransport::~CurlTransport() = default;

Expected<std::unique_ptr<CurlTransport>> CurlTransport::create(const TlsFiles& files,
                                                               const DownloadEndpoint& endpoint) {
  const auto stamps = tls_stamps(files);
  constexpr std::array keys{"update.tls_client_cert_file", "update.tls_client_key_file",
                            "update.tls_ca_file"};
  for (std::size_t index = 0; index < keys.size(); ++index) {
    if (!stamps.at(index)) {
      return make_error(Errc::config_invalid, std::string{"unavailable "} + keys.at(index));
    }
  }
  return std::unique_ptr<CurlTransport>{
      new CurlTransport{std::make_unique<Impl>(files, endpoint, stamps)}};
}

Expected<Done> CurlTransport::get(const HttpRequest& request, ByteSink& sink,
                                  const ResponseHead& on_head, const Progress& progress,
                                  std::stop_token stop) {
  const auto admitted = impl_->endpoint.admit(request.url);
  if (!admitted) {
    return Unexpected<Error>{admitted.error()};
  }
  if (!on_head) {
    return make_error(Errc::invalid_argument, "missing download response callback");
  }
  if (!valid_range_request(request)) {
    return make_error(Errc::invalid_argument, "Range requires a usable If-Range validator");
  }
  auto refreshed = impl_->refresh();
  if (!refreshed) {
    return refreshed;
  }
  Exchange exchange{sink, on_head, progress, std::move(stop)};
  if (progress_callback(&exchange, 0, 0, 0, 0) != 0) {
    return exchange.finish(CURLE_ABORTED_BY_CALLBACK);
  }

  auto* handle = impl_->handle.get();
  const auto url = parse_url(admitted.value());
  Headers headers{nullptr, curl_slist_free_all};
  std::string range;
  if (request.range_start && request.if_range) {
    range = std::to_string(*request.range_start) + "-";
    headers.reset(curl_slist_append(nullptr, ("If-Range: " + *request.if_range).c_str()));
    if (!headers) {
      throw std::bad_alloc{};
    }
  }
  if (!url || curl_easy_setopt(handle, CURLOPT_CURLU, url.get()) != CURLE_OK ||
      curl_easy_setopt(handle, CURLOPT_RANGE, range.empty() ? nullptr : range.c_str()) !=
          CURLE_OK ||
      curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers.get()) != CURLE_OK ||
      !set_callbacks(handle, exchange)) {
    impl_->handle.reset();
    return make_error(Errc::network_failed, "cannot configure download request");
  }
  const auto code = curl_easy_perform(handle);
  curl_easy_reset(handle);  // Drop all borrowed pointers but retain connections and TLS sessions.
  if (!set_static_options(handle, impl_->files)) {
    impl_->handle.reset();
  }
  return exchange.finish(code);
}

}  // namespace phm::runtime::download
