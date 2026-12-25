// SPDX-License-Identifier: Apache-2.0
#include "download/transfer.hpp"

#include <openssl/evp.h>

#include <array>
#include <limits>
#include <nlohmann/json.hpp>
#include <utility>

namespace phm::runtime::download::detail {
namespace {

using Json = nlohmann::json;
constexpr std::string_view kHex = "0123456789abcdef";

std::string hex_bytes(std::string_view bytes) {
  std::string text;
  text.reserve(bytes.size() * 2);
  for (const auto character : bytes) {
    const auto byte = static_cast<unsigned char>(character);
    text.push_back(kHex.at(byte >> 4));
    text.push_back(kHex.at(byte & 0x0f));
  }
  return text;
}

std::optional<std::string> validator_bytes(std::string_view hex) {
  if (hex.empty() || hex.size() % 2 != 0) {
    return std::nullopt;
  }
  std::string value;
  value.reserve(hex.size() / 2);
  while (!hex.empty()) {
    const auto high = kHex.find(hex.front());
    const auto low = kHex.find(hex.at(1));
    if (high == std::string_view::npos || low == std::string_view::npos) {
      return std::nullopt;
    }
    const auto byte = (high * 16) + low;
    if (byte < 0x20 || byte == 0x7f) {
      return std::nullopt;
    }
    value.push_back(static_cast<char>(byte));
    hex.remove_prefix(2);
  }
  return value;
}

struct Prefix {
  std::string location;
  std::optional<std::string> validator;
  std::optional<std::uint64_t> total;
  std::uint64_t length = 0;
  bool complete = false;
};

std::optional<std::uint64_t> number(const Json& value) {
  return value.is_number_unsigned() ? std::optional{value.get<std::uint64_t>()} : std::nullopt;
}

Prefix decode_prefix(std::string_view text) {
  const auto json = Json::parse(text, nullptr, false);
  if (!json.is_object() || !json.contains("location") || !json.contains("length") ||
      !json.contains("complete") || !json.contains("total") || !json.contains("validator_hex")) {
    return {};
  }
  const auto length = number(json.at("length"));
  if (!length || !json.at("location").is_string() || !json.at("complete").is_boolean()) {
    return {};
  }
  Prefix prefix{.location = json.at("location").get<std::string>(),
                .validator = {},
                .total = number(json.at("total")),
                .length = *length,
                .complete = json.at("complete").get<bool>()};
  if (json.at("validator_hex").is_string()) {
    prefix.validator = validator_bytes(json.at("validator_hex").get_ref<const std::string&>());
  }
  return prefix;
}

std::string encode_prefix(const Prefix& prefix) {
  return Json{
      {"location", prefix.location},
      {"validator_hex", prefix.validator ? Json(hex_bytes(*prefix.validator)) : Json(nullptr)},
      {"total", prefix.total ? Json(*prefix.total) : Json(nullptr)},
      {"length", prefix.length},
      {"complete", prefix.complete}}
      .dump();
}

bool can_resume(const Prefix& prefix, std::uint64_t size, const TransferFile& file,
                std::string_view location) {
  return size != 0 && prefix.location == location && prefix.length <= size && prefix.length > 0 &&
         prefix.validator && prefix.total && prefix.length < *prefix.total &&
         (!file.signed_size || prefix.total == file.signed_size);
}

bool matches_validator(const HttpResponse& head, std::string_view value) {
  const auto& actual = value.starts_with('"') ? head.etag : head.last_modified;
  return !actual || *actual == value;
}

bool admits_range(const HttpResponse& head, const Prefix& prefix) {
  if (!head.framing_valid || !head.content_range || !prefix.total || !prefix.validator) {
    return false;
  }
  const auto& range = *head.content_range;
  return range.start == prefix.length && range.start <= range.end && range.total == *prefix.total &&
         range.end < range.total && range.end + 1 == range.total &&
         (!head.content_length || *head.content_length == range.total - range.start) &&
         matches_validator(head, *prefix.validator);
}

class Body final : public ByteSink {
 public:
  Body(PartFile& part, std::optional<std::uint64_t> limit) : part_(part), limit_(limit) {}

  void admit(std::optional<std::uint64_t> total) {
    admitted_ = true;
    if (total && (!limit_ || *total < *limit_)) {
      limit_ = total;
    }
  }

  [[nodiscard]] Expected<Done> write(std::span<const std::byte> bytes) override {
    if (!admitted_) {
      return make_error(Errc::network_failed, "body received before admission");
    }
    const auto limit = limit_.value_or(std::numeric_limits<std::uint64_t>::max());
    if (part_.size() > limit || bytes.size() > limit - part_.size()) {
      overrun_ = true;
      return make_error(Errc::network_failed, "response exceeds the admitted length");
    }
    return part_.append(bytes);
  }

  [[nodiscard]] bool overrun() const noexcept { return overrun_; }
  [[nodiscard]] bool admitted() const noexcept { return admitted_; }

 private:
  // Bound to the same open candidate for the lifetime of this callback.
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
  PartFile& part_;
  std::optional<std::uint64_t> limit_;
  bool admitted_ = false;
  bool overrun_ = false;
};

class Transfer {
 public:
  Transfer(HttpTransport& http, StagingArea& staging, const TransferFile& file, PartFile& part)
      : http_(http),
        staging_(staging),
        file_(file),
        part_(part),
        key_(file_key("transfer-", file.name)),
        location_(file_key("", file.url)) {}

  [[nodiscard]] Expected<TransferStatus> fetch(bool local_empty, const Progress& eligible,
                                               const std::stop_token& stop);

 private:
  [[nodiscard]] Expected<Done> reset();
  [[nodiscard]] Expected<Done> checkpoint(Prefix prefix, bool complete);
  [[nodiscard]] Expected<Done> head(const HttpResponse& response, bool ranged, Prefix& prefix,
                                    Body& body, int& status);
  [[nodiscard]] Expected<TransferStatus> request(Prefix prefix, const Progress& eligible,
                                                 const std::stop_token& stop, bool ranged);

  // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
  HttpTransport& http_;
  StagingArea& staging_;
  const TransferFile& file_;
  PartFile& part_;
  // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
  std::string key_;
  std::string location_;
};

Expected<Done> Transfer::reset() {
  auto removed = staging_.remove_metadata(file_.version, key_);
  if (!removed) {
    return removed;
  }
  return part_.truncate_to_zero();
}

Expected<Done> Transfer::checkpoint(Prefix prefix, bool complete) {
  if (const auto synced = part_.sync(); !synced) {
    return synced;
  }
  prefix.length = part_.size();
  prefix.complete = complete;
  return staging_.write_metadata(file_.version, key_, encode_prefix(prefix));
}

Expected<Done> Transfer::head(const HttpResponse& response, bool ranged, Prefix& prefix, Body& body,
                              int& status) {
  status = response.status;
  if (status == 416 && ranged) {
    auto cleared = reset();
    if (!cleared) {
      status = 0;
    }
    return cleared;
  }
  if (status == 200) {
    if (const auto cleared = reset(); !cleared) {
      return cleared;
    }
    prefix = Prefix{.location = location_,
                    .validator = strong_validator(response),
                    .total = response.content_length};
    const bool size_allowed = !response.content_length || !file_.signed_size ||
                              *response.content_length <= *file_.signed_size;
    if (response.framing_valid && !response.content_range && size_allowed) {
      body.admit(prefix.total);
      return Done{};
    }
  } else if (status == 206) {
    if (ranged && admits_range(response, prefix)) {
      body.admit(prefix.total);
      return Done{};
    }
    if (const auto cleared = reset(); !cleared) {
      return cleared;
    }
  } else {
    return Done{};
  }
  return make_error(Errc::network_failed, "invalid download response framing");
}

Expected<TransferStatus> Transfer::request(Prefix prefix, const Progress& eligible,
                                           const std::stop_token& stop, bool ranged) {
  if (stop.stop_requested()) {
    return make_error(Errc::busy, "download stopped");
  }
  if (const auto allowed = eligible(); !allowed) {
    return Unexpected<Error>{allowed.error()};
  }
  int status = 0;
  Body body{part_, file_.signed_size};
  const HttpRequest request{.url = file_.url,
                            .range_start = ranged ? std::optional{prefix.length} : std::nullopt,
                            .if_range = ranged ? prefix.validator : std::nullopt};
  const auto result = http_.get(
      request, body,
      [&](const HttpResponse& response) { return head(response, ranged, prefix, body, status); },
      eligible, stop);
  if (body.overrun()) {
    if (const auto cleared = reset(); !cleared) {
      return Unexpected<Error>{cleared.error()};
    }
    const auto removed = staging_.remove_part(file_.version, file_.name);
    return removed ? make_error(Errc::network_failed, "response exceeds the admitted length")
                   : Unexpected<Error>{removed.error()};
  }
  if (status == 404 || status == 410) {
    return TransferStatus::unavailable;
  }
  if (status == 416 && ranged && (result || result.error().code == Errc::network_failed)) {
    return TransferStatus::retry_from_zero;
  }
  if (!body.admitted()) {
    return result ? make_error(Errc::network_failed, "unexpected download response")
                  : Unexpected<Error>{result.error()};
  }
  const bool framed = result && (!prefix.total || part_.size() == *prefix.total);
  if (const auto saved = checkpoint(prefix, framed); !saved) {
    return Unexpected<Error>{saved.error()};
  }
  if (!result && result.error().code != Errc::network_failed) {
    return Unexpected<Error>{result.error()};
  }
  if (framed || (file_.signed_size && part_.size() == *file_.signed_size)) {
    return TransferStatus::complete;
  }
  return make_error(Errc::network_failed, "download response is incomplete");
}

Expected<TransferStatus> Transfer::fetch(bool local_empty, const Progress& eligible,
                                         const std::stop_token& stop) {
  if (key_.empty() || location_.empty()) {
    return make_error(Errc::io_failed, "could not fingerprint download metadata");
  }
  auto stored = staging_.read_metadata(file_.version, key_);
  if (!stored) {
    return Unexpected<Error>{stored.error()};
  }
  auto prefix = decode_prefix(stored.value().value_or(""));
  const auto size = part_.size();
  if (file_.signed_size && size > *file_.signed_size) {
    if (const auto cleared = reset(); !cleared) {
      return Unexpected<Error>{cleared.error()};
    }
    prefix = {};
  }
  if (local_empty ||
      (file_.signed_size && part_.size() != 0 && part_.size() == *file_.signed_size) ||
      (prefix.complete && prefix.length == part_.size() && prefix.location == location_)) {
    return TransferStatus::existing;
  }
  if (can_resume(prefix, part_.size(), file_, location_)) {
    if (const auto truncated = part_.truncate_to(prefix.length); !truncated) {
      return Unexpected<Error>{truncated.error()};
    }
    auto ranged = request(std::move(prefix), eligible, stop, true);
    if (!ranged || ranged.value() != TransferStatus::retry_from_zero) {
      return ranged;
    }
  }
  if (const auto cleared = reset(); !cleared) {
    return Unexpected<Error>{cleared.error()};
  }
  return request({}, eligible, stop, false);
}

}  // namespace

std::string file_key(std::string_view prefix, std::string_view name) {
  std::array<unsigned char, 32> hash{};
  unsigned int length = 0;
  if (EVP_Digest(name.data(), name.size(), hash.data(), &length, EVP_sha256(), nullptr) != 1 ||
      length != hash.size()) {
    return {};
  }
  constexpr std::string_view hex = "0123456789abcdef";
  std::string result{prefix};
  result.reserve(result.size() + (2 * hash.size()));
  for (const auto byte : hash) {
    result.push_back(hex.at(byte >> 4));
    result.push_back(hex.at(byte & 0x0F));
  }
  return result;
}

Expected<TransferStatus> fetch_candidate(HttpTransport& http, StagingArea& staging,
                                         const TransferFile& file, PartFile& part, bool local_empty,
                                         const Progress& eligible, const std::stop_token& stop) {
  return Transfer{http, staging, file, part}.fetch(local_empty, eligible, stop);
}

}  // namespace phm::runtime::download::detail
