// SPDX-License-Identifier: Apache-2.0
#include <openssl/evp.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>
#include <phm/runtime/download/registration.hpp>
#include <phm/runtime/state/state_store.hpp>
#include <utility>

namespace phm::runtime::download {
namespace {

using Json = nlohmann::json;
constexpr auto kDenialKey = "download_registration_denial";

std::optional<RegistrationState> parse_status(const Json& status) {
  if (status == "pending") {
    return RegistrationState::pending;
  }
  if (status == "active") {
    return RegistrationState::active;
  }
  if (status == "retired") {
    return RegistrationState::retired;
  }
  return std::nullopt;
}

Expected<std::string> content_digest(std::string_view bytes) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  unsigned int length = 0;
  if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 ||
      length != digest.size()) {
    return make_error(Errc::io_failed, "could not digest the registration cache");
  }
  constexpr std::string_view hex = "0123456789abcdef";
  std::string result;
  result.reserve(digest.size() * 2);
  for (const auto byte : digest) {
    result += hex.at(byte >> 4U);
    result += hex.at(byte & 0xfU);
  }
  return result;
}

Expected<RegistrationStatus> parse_cache(std::string_view bytes) {
  const auto cache = Json::parse(bytes, nullptr, false);
  if (!cache.is_object() || !cache.contains("status")) {
    return make_error(Errc::parse_failed, "missing registration cache status");
  }
  const auto status = parse_status(cache.at("status"));
  if (!status) {
    return make_error(Errc::parse_failed, "invalid registration cache status");
  }
  RegistrationStatus result{
      .status = *status, .stop_reason = std::nullopt, .last_registered_at = std::nullopt};
  const auto reason = cache.find("stop_reason");
  if (reason != cache.end() && !reason->is_null()) {
    if (!reason->is_string()) {
      return make_error(Errc::parse_failed, "invalid registration cache stop_reason");
    }
    result.stop_reason = reason->get<std::string>();
  }
  const auto time = cache.find("last_registered_at");
  if (time != cache.end() && !time->is_null()) {
    if (const auto* text = time->get_ptr<const std::string*>()) {
      result.last_registered_at = parse_wall_time(*text);
    }
    if (!result.last_registered_at) {
      return make_error(Errc::parse_failed, "invalid registration cache last_registered_at");
    }
  }
  if (reason == cache.end() || time == cache.end()) {
    auto digest = content_digest(bytes);
    if (!digest) {
      return Unexpected<Error>{digest.error()};
    }
    result.legacy_cache_sha256 = std::move(digest).value();
  }
  return result;
}

std::string encode_baseline(const std::optional<RegistrationStatus>& baseline) {
  if (!baseline) {
    return "null";
  }
  if (baseline->legacy_cache_sha256) {
    return Json{{"legacy_cache_sha256", *baseline->legacy_cache_sha256}}.dump();
  }
  const auto registered = baseline->last_registered_at;
  return Json{
      {"last_registered_at", registered ? Json(format_wall_time(*registered)) : Json(nullptr)}}
      .dump();
}

bool valid_digest(std::string_view digest) {
  return digest.size() == SHA256_DIGEST_LENGTH * 2 && std::ranges::all_of(digest, [](char byte) {
           return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f');
         });
}

enum class LatchAction : std::uint8_t { keep, establish, release };

Expected<LatchAction> evaluate_timestamp(const Json& time, const RegistrationStatus& current) {
  std::optional<WallTime> registered;
  if (const auto* text = time.get_ptr<const std::string*>()) {
    registered = parse_wall_time(*text);
  }
  if (!time.is_null() && !registered) {
    return make_error(Errc::parse_failed, "invalid registration denial timestamp");
  }
  return current.in_service() && current.last_registered_at &&
                 registered != current.last_registered_at
             ? LatchAction::release
             : LatchAction::keep;
}

Expected<LatchAction> evaluate_latch(std::string_view saved, const RegistrationStatus& current) {
  const auto baseline = Json::parse(saved, nullptr, false);
  if (baseline.is_null()) {
    return LatchAction::establish;
  }
  if (const auto time = baseline.find("last_registered_at"); time != baseline.end()) {
    return evaluate_timestamp(*time, current);
  }
  if (const auto digest = baseline.find("legacy_cache_sha256"); digest != baseline.end()) {
    const auto* text = digest->get_ptr<const std::string*>();
    if (text != nullptr && valid_digest(*text)) {
      return current.in_service() && current.legacy_cache_sha256 != *text ? LatchAction::release
                                                                          : LatchAction::keep;
    }
  }
  return make_error(Errc::parse_failed, "invalid registration denial baseline");
}

}  // namespace

RegistrationCacheFile::RegistrationCacheFile(std::filesystem::path file) : file_{std::move(file)} {}

Expected<RegistrationStatus> RegistrationCacheFile::read() {
  const auto bytes = state::make_posix_file_ops()->read_file(file_);
  if (!bytes) {
    return Unexpected<Error>{bytes.error()};
  }
  if (!bytes.value()) {
    return make_error(Errc::not_found, "registration cache file is missing");
  }
  return parse_cache(*bytes.value());
}

RegistrationGate::RegistrationGate(RegistrationSource& source, state::StateStore& store)
    : source_{source}, store_{store} {}

Expected<Done> RegistrationGate::persist_denial() {
  if (!pending_denial_) {
    return Done{};
  }
  const auto written = store_.get().update([this](const state::StateDocument& current) {
    auto next = current;
    next.unknown.try_emplace(kDenialKey, *pending_denial_);
    return next;
  });
  if (!written) {
    return Unexpected<Error>{written.error()};
  }
  pending_denial_.reset();
  return Done{};
}

Expected<Done> RegistrationGate::deny() {
  if (!pending_denial_ && !store_.get().document().unknown.contains(kDenialKey)) {
    if (auto latest = source_.get().read()) {
      last_valid_ = std::move(latest).value();
    }
    pending_denial_ = encode_baseline(last_valid_);
  }
  return persist_denial();
}

Expected<bool> RegistrationGate::check() {
  if (const auto persisted = persist_denial(); !persisted) {
    return Unexpected<Error>{persisted.error()};
  }
  auto current = source_.get().read();
  if (!current) {
    return Unexpected<Error>{current.error()};
  }
  last_valid_ = std::move(current).value();
  return check_latch(*last_valid_);
}

Expected<bool> RegistrationGate::check_latch(const RegistrationStatus& status) {
  const auto& members = store_.get().document().unknown;
  const auto saved = members.find(kDenialKey);
  if (saved == members.end()) {
    return status.in_service();
  }
  const auto action = evaluate_latch(saved->second, status);
  if (!action) {
    return Unexpected<Error>{action.error()};
  }
  if (action.value() == LatchAction::keep) {
    return false;
  }
  return update_baseline(saved->second, status);
}

Expected<bool> RegistrationGate::update_baseline(std::string_view expected,
                                                 const RegistrationStatus& status) {
  // StateStore rereads and replaces its current document under the lock.
  const std::string observed{expected};
  const auto written = store_.get().update(
      [&status, &observed](const state::StateDocument& doc) -> Expected<state::StateDocument> {
        auto next = doc;
        auto saved = next.unknown.find(kDenialKey);
        if (saved == next.unknown.end() || saved->second != observed) {
          return next;
        }
        if (observed == "null") {
          saved->second = encode_baseline(status);
        } else {
          next.unknown.erase(saved);
        }
        return next;
      });
  if (!written) {
    return Unexpected<Error>{written.error()};
  }
  return status.in_service() && !written.value().unknown.contains(kDenialKey);
}

}  // namespace phm::runtime::download
