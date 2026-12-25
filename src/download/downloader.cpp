// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/download/downloader.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <new>
#include <set>
#include <utility>

#include "download/schedule.hpp"
#include "download/terminal.hpp"
#include "download/transfer.hpp"

namespace phm::runtime::download {
namespace {

using detail::TransferFile;
using detail::TransferStatus;
using SteadyTime = std::chrono::steady_clock::time_point;
using namespace std::chrono_literals;

constexpr std::string_view kManifest = "manifest.json";
constexpr std::string_view kSignature = "manifest.json.sig";
constexpr std::string_view kBundle = "bundle.raucb";

StagedVersion identity(const update::ChannelTarget& target) {
  return {.channel = target.channel, .version = target.version, .artifact_id = target.artifact_id};
}

bool unacknowledged_unavailability(const state::StateDocument& document,
                                   const StagedVersion& version) {
  return std::ranges::any_of(document.unacknowledged_results, [&](const auto& result) {
    return result.code == ResultCode::rejected_unavailable && result.channel == version.channel &&
           result.artifact_id == version.artifact_id && result.version == version.version;
  });
}

Expected<std::string> admit(const DownloadEndpoint& endpoint,
                            const std::optional<std::string>& url) {
  if (!url) {
    return make_error(Errc::invalid_argument, "missing download URL");
  }
  return endpoint.admit(*url);
}

bool collides_with_parts(const std::vector<ListedFile>& files) {
  std::set<std::string, std::less<>> paths;
  for (const auto& entry : files) {
    for (auto slash = entry.path.find('/'); slash != std::string::npos;
         slash = entry.path.find('/', slash + 1)) {
      paths.insert(entry.path.substr(0, slash));
    }
    paths.insert(entry.path);
  }
  return std::ranges::any_of(files,
                             [&](const auto& file) { return paths.contains(file.path + ".part"); });
}

struct TerminalIntent {
  StagedVersion version;
  std::optional<ResultCode> code;
  std::string path;
};

struct HashRetry {
  bool delete_first = false;
  std::chrono::milliseconds wait{};
};

Expected<HashRetry> decode_retry(std::string_view text) {
  if (text == "ready") {
    return HashRetry{};
  }
  if (text.size() < 3 || (text.at(0) != 'd' && text.at(0) != 'w') || text.at(1) != ':') {
    return make_error(Errc::parse_failed, "invalid hash retry metadata");
  }
  std::chrono::milliseconds::rep count = 0;
  const auto number = text.substr(2);
  // from_chars takes a half-open range.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const auto* end = number.data() + number.size();
  // The end pointer bounds the input.
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
  const auto parsed = std::from_chars(number.data(), end, count);
  if (parsed.ec != std::errc{} || parsed.ptr != end || count <= 0 ||
      count > std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::duration::max())
                  .count()) {
    return make_error(Errc::parse_failed, "invalid hash retry wait");
  }
  return HashRetry{.delete_first = text.at(0) == 'd', .wait = std::chrono::milliseconds{count}};
}

}  // namespace

struct Downloader::Impl {
  // References bind one implementation to its caller-owned dependencies.
  // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members,misc-non-private-member-variables-in-classes)
  HttpTransport& http;
  const DownloadEndpoint& endpoint;
  StagingArea& staging;
  RegistrationGate& registration;
  Backoff& backoff;
  state::StateStore& store;
  const Clock& clock;
  std::map<std::filesystem::path, SteadyTime> refetch_at;
  std::optional<TerminalIntent> pending_write;
  bool registration_stopped = false;
  // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members,misc-non-private-member-variables-in-classes)

  [[nodiscard]] Expected<StageOutcome> stage(const update::ChannelTarget& target,
                                             ManifestGate* gate, const std::stop_token& stop);
  [[nodiscard]] Expected<StageOutcome> stage_locked(const update::ChannelTarget& target,
                                                    ManifestGate* gate,
                                                    const std::stop_token& stop);
  [[nodiscard]] Expected<StageOutcome> image(const update::ChannelTarget& target,
                                             const std::stop_token& stop);
  [[nodiscard]] Expected<StageOutcome> directory(const update::ChannelTarget& target,
                                                 ManifestGate& gate, const std::stop_token& stop);
  [[nodiscard]] Expected<StageOutcome> payload(const update::ChannelTarget& target,
                                               ManifestGate& gate, const ListedFile& entry,
                                               const std::string& url, const std::stop_token& stop);
  [[nodiscard]] Expected<StageOutcome> verify_candidate(const StagedVersion& version,
                                                        const ListedFile& entry,
                                                        const TransferFile& file,
                                                        const verify::CheckOutcome& outcome);
  [[nodiscard]] Expected<StageOutcome> plain_file(const TransferFile& file,
                                                  const std::stop_token& stop);
  [[nodiscard]] Expected<TransferStatus> transfer(const TransferFile& file, PartFile& part,
                                                  bool local_empty, const std::stop_token& stop);
  [[nodiscard]] Expected<Done> eligible();
  [[nodiscard]] Expected<StageOutcome> finish(const StagedVersion& version,
                                              std::optional<ResultCode> code,
                                              std::string_view path = {});
  [[nodiscard]] Expected<std::optional<TerminalDownload>> recover(std::string_view channel);
  [[nodiscard]] Expected<Done> flush_terminal();
  [[nodiscard]] Expected<Done> cleanup_retry(const TransferFile& file, std::string_view key,
                                             std::chrono::milliseconds wait);
  [[nodiscard]] Expected<bool> refetch_ready(const TransferFile& file, std::string_view key,
                                             const HashRetry& retry);
};

Expected<Done> Downloader::Impl::eligible() {
  const auto allowed = registration.check();
  registration_stopped = !allowed || !allowed.value();
  if (registration_stopped) {
    return make_error(Errc::busy, "registration does not allow downloads");
  }
  return Done{};
}

Expected<TransferStatus> Downloader::Impl::transfer(const TransferFile& file, PartFile& part,
                                                    bool local_empty, const std::stop_token& stop) {
  auto result = detail::fetch_candidate(
      http, staging, file, part, local_empty, [this] { return eligible(); }, stop);
  if (!result && result.error().code == Errc::edge_not_active) {
    registration_stopped = true;
    if (const auto denied = registration.deny(); !denied) {
      return Unexpected<Error>{denied.error()};
    }
  }
  if (result && result.value() != TransferStatus::existing) {
    backoff.record_success();
  }
  return result;
}

Expected<Done> Downloader::Impl::flush_terminal() {
  if (!pending_write) {
    return Done{};
  }
  const auto& intent = *pending_write;
  auto saved = detail::save_pending_download(store, intent.version, intent.code, intent.path);
  if (saved) {
    pending_write.reset();
  }
  return saved;
}

Expected<std::optional<TerminalDownload>> Downloader::Impl::recover(std::string_view channel) {
  if (const auto saved = flush_terminal(); !saved) {
    return Unexpected<Error>{saved.error()};
  }
  const auto pending = detail::pending_download(store, channel);
  if (!pending) {
    return Unexpected<Error>{pending.error()};
  }
  if (!pending.value()) {
    return std::optional<TerminalDownload>{};
  }
  const auto& value = *pending.value();
  const auto dir = staging.version_dir(value.version);
  std::erase_if(refetch_at, [&dir](const auto& entry) { return entry.first.parent_path() == dir; });
  if (const auto removed = staging.remove_version(value.version); !removed) {
    return Unexpected<Error>{removed.error()};
  }
  if (const auto code = value.code) {
    return std::optional{TerminalDownload{
        .version = value.version, .code = *code, .path = value.path, .revision = value.revision}};
  }
  const auto consumed = detail::consume_pending_download(store, value, {});
  return consumed ? Expected<std::optional<TerminalDownload>>{std::nullopt}
                  : Unexpected<Error>{consumed.error()};
}

Expected<StageOutcome> Downloader::Impl::finish(const StagedVersion& version,
                                                std::optional<ResultCode> code,
                                                std::string_view path) {
  pending_write = TerminalIntent{.version = version, .code = code, .path = std::string{path}};
  const auto recovered = recover(version.channel);
  if (!recovered) {
    return Unexpected<Error>{recovered.error()};
  }
  if (recovered.value()) {
    return StageOutcome{.status = StageStatus::rejected,
                        .rejection = recovered.value()->code,
                        .path = recovered.value()->path};
  }
  return StageOutcome{.status = StageStatus::no_action};
}

Expected<StageOutcome> Downloader::Impl::plain_file(const TransferFile& file,
                                                    const std::stop_token& stop) {
  const auto complete = staging.is_complete(file.version, file.name);
  if (!complete) {
    return Unexpected<Error>{complete.error()};
  }
  if (complete.value()) {
    return StageOutcome{};
  }
  auto part = staging.open_part(file.version, file.name);
  if (!part) {
    return Unexpected<Error>{part.error()};
  }
  const auto fetched = transfer(file, part.value(), false, stop);
  if (!fetched) {
    return Unexpected<Error>{fetched.error()};
  }
  if (fetched.value() == TransferStatus::unavailable) {
    return finish(file.version, ResultCode::rejected_unavailable);
  }
  const auto published = std::move(part).value().complete();
  return published ? Expected<StageOutcome>{StageOutcome{}} : Unexpected<Error>{published.error()};
}

Expected<Done> Downloader::Impl::cleanup_retry(const TransferFile& file, std::string_view key,
                                               std::chrono::milliseconds wait) {
  if (const auto removed = staging.remove_file(file.version, file.name); !removed) {
    return removed;
  }
  if (const auto removed = staging.remove_part(file.version, file.name); !removed) {
    return removed;
  }
  const auto transfer_key = detail::file_key("transfer-", file.name);
  if (const auto removed = staging.remove_metadata(file.version, transfer_key); !removed) {
    return removed;
  }
  return staging.write_metadata(file.version, key, "w:" + std::to_string(wait.count()));
}

Expected<bool> Downloader::Impl::refetch_ready(const TransferFile& file, std::string_view key,
                                               const HashRetry& retry) {
  if (retry.delete_first) {
    const auto cleaned = cleanup_retry(file, key, retry.wait);
    if (!cleaned) {
      return Unexpected<Error>{cleaned.error()};
    }
  }
  if (retry.wait == 0ms) {
    return true;
  }
  const auto key_path = staging.version_dir(file.version) / key;
  const auto now = clock.steady_now();
  const auto deadline =
      refetch_at.try_emplace(key_path, detail::steady_after(now, retry.wait)).first;
  if (now < deadline->second || !backoff.may_attempt()) {
    return false;
  }
  const auto saved = staging.write_metadata(file.version, key, "ready");
  if (!saved) {
    return Unexpected<Error>{saved.error()};
  }
  refetch_at.erase(deadline);
  return true;
}

Expected<StageOutcome> Downloader::Impl::verify_candidate(const StagedVersion& version,
                                                          const ListedFile& entry,
                                                          const TransferFile& file,
                                                          const verify::CheckOutcome& outcome) {
  if (outcome.status == verify::CheckStatus::redownload && outcome.path == entry.path) {
    const auto retry = detail::file_key("hash-retry-", file.name);
    const auto wait = backoff.record_failure();
    const auto saved = staging.write_metadata(version, retry, "d:" + std::to_string(wait.count()));
    if (!saved) {
      return Unexpected<Error>{saved.error()};
    }
    refetch_at.insert_or_assign(staging.version_dir(version) / retry, backoff.next_attempt());
    const auto deleted = cleanup_retry(file, retry, wait);
    return deleted ? Expected<StageOutcome>{StageOutcome{.status = StageStatus::waiting_backoff}}
                   : Unexpected<Error>{deleted.error()};
  }
  if (outcome.status == verify::CheckStatus::rejected &&
      outcome.code == ResultCode::rejected_hash && outcome.path == entry.path) {
    return finish(version, ResultCode::rejected_hash, entry.path);
  }
  return make_error(Errc::invalid_argument, "unexpected payload gate decision");
}

Expected<StageOutcome> Downloader::Impl::payload(const update::ChannelTarget& target,
                                                 ManifestGate& gate, const ListedFile& entry,
                                                 const std::string& url,
                                                 const std::stop_token& stop) {
  const auto version = identity(target);
  const auto name = "files/" + entry.path;
  const TransferFile file{.version = version, .name = name, .url = url, .signed_size = entry.size};
  const auto key = detail::file_key("hash-retry-", name);
  const auto recorded = staging.read_metadata(version, key);
  if (!recorded) {
    return Unexpected<Error>{recorded.error()};
  }
  auto attempt = verify::PayloadAttempt::initial;
  const auto& retry_text = recorded.value();
  if (retry_text) {
    attempt = verify::PayloadAttempt::clean_refetch;
    const auto retry = decode_retry(*retry_text);
    if (!retry) {
      return Unexpected<Error>{retry.error()};
    }
    const auto ready = refetch_ready(file, key, retry.value());
    if (!ready) {
      return Unexpected<Error>{ready.error()};
    }
    if (!ready.value()) {
      return StageOutcome{.status = StageStatus::waiting_backoff};
    }
  }
  auto existing = staging.open_complete(version, name);
  if (!existing) {
    return Unexpected<Error>{existing.error()};
  }
  if (const auto& final = existing.value()) {
    const auto checked = gate.check_file(target, entry, final->fd(), attempt);
    if (!checked) {
      return Unexpected<Error>{checked.error()};
    }
    return checked.value().status == verify::CheckStatus::passed
               ? Expected<StageOutcome>{StageOutcome{}}
               : verify_candidate(version, entry, file, checked.value());
  }
  auto part = staging.open_part(version, name);
  if (!part) {
    return Unexpected<Error>{part.error()};
  }
  const auto fetched = transfer(file, part.value(), entry.size == 0 && !retry_text, stop);
  if (!fetched) {
    return Unexpected<Error>{fetched.error()};
  }
  if (fetched.value() == TransferStatus::unavailable) {
    return finish(version, ResultCode::rejected_unavailable);
  }
  const auto checked = gate.check_file(target, entry, part.value().fd(), attempt);
  if (!checked) {
    return Unexpected<Error>{checked.error()};
  }
  if (checked.value().status != verify::CheckStatus::passed) {
    return verify_candidate(version, entry, file, checked.value());
  }
  const auto published = std::move(part).value().complete();
  return published ? Expected<StageOutcome>{StageOutcome{}} : Unexpected<Error>{published.error()};
}

Expected<StageOutcome> Downloader::Impl::directory(const update::ChannelTarget& target,
                                                   ManifestGate& gate,
                                                   const std::stop_token& stop) {
  const auto version = identity(target);
  const auto manifest = admit(endpoint, target.manifest_url);
  const auto signature = admit(endpoint, target.signature_url);
  if (!manifest || !signature) {
    return make_error(Errc::invalid_argument, "invalid manifest pair URL");
  }
  auto manifest_result = plain_file(
      {.version = version, .name = kManifest, .url = manifest.value(), .signed_size = {}}, stop);
  if (!manifest_result || manifest_result.value().status != StageStatus::staged) {
    return manifest_result;
  }
  auto sign_result = plain_file(
      {.version = version, .name = kSignature, .url = signature.value(), .signed_size = {}}, stop);
  if (!sign_result || sign_result.value().status != StageStatus::staged) {
    return sign_result;
  }
  const auto dir = staging.version_dir(version);
  auto decision =
      gate.check_manifest(target, {.manifest = dir / kManifest, .signature = dir / kSignature});
  if (!decision) {
    return Unexpected<Error>{decision.error()};
  }
  if (decision.value().rejection || decision.value().no_action) {
    return finish(version, decision.value().rejection);
  }
  const auto& files = decision.value().files;
  if (collides_with_parts(files)) {
    return make_error(Errc::invalid_argument, "manifest path collides with a partial file");
  }
  std::vector<std::string> urls;
  urls.reserve(files.size());
  for (const auto& entry : files) {
    auto url = resolve_listed_url(endpoint, manifest.value(), entry.path);
    if (!url) {
      return Unexpected<Error>{url.error()};
    }
    urls.push_back(std::move(url).value());
  }
  std::vector<std::string> signed_paths;
  signed_paths.reserve(files.size());
  for (std::size_t index = 0; index < files.size(); ++index) {
    const auto& file = files.at(index);
    auto outcome = payload(target, gate, file, urls.at(index), stop);
    if (!outcome || outcome.value().status != StageStatus::staged) {
      return outcome;
    }
    signed_paths.push_back(file.path);
  }
  const auto retained = staging.retain_payloads(version, signed_paths);
  return retained ? Expected<StageOutcome>{StageOutcome{}} : Unexpected<Error>{retained.error()};
}

Expected<StageOutcome> Downloader::Impl::image(const update::ChannelTarget& target,
                                               const std::stop_token& stop) {
  const auto url = admit(endpoint, target.bundle_url);
  if (!url) {
    return Unexpected<Error>{url.error()};
  }
  return plain_file(
      {.version = identity(target), .name = kBundle, .url = url.value(), .signed_size = {}}, stop);
}

Expected<StageOutcome> Downloader::Impl::stage_locked(const update::ChannelTarget& target,
                                                      ManifestGate* gate,
                                                      const std::stop_token& stop) {
  const auto terminal = recover(target.channel);
  if (!terminal) {
    return Unexpected<Error>{terminal.error()};
  }
  if (const auto& outcome = terminal.value()) {
    if (outcome->version != identity(target)) {
      return StageOutcome{.status = StageStatus::pending_terminal};
    }
    return StageOutcome{
        .status = StageStatus::rejected, .rejection = outcome->code, .path = outcome->path};
  }
  if (stop.stop_requested()) {
    return StageOutcome{.status = StageStatus::stopped};
  }
  if (const auto allowed = eligible(); !allowed) {
    return StageOutcome{.status = StageStatus::not_in_service};
  }
  const auto version = identity(target);
  if (unacknowledged_unavailability(store.document(), version)) {
    return StageOutcome{.status = StageStatus::no_action};
  }
  const auto bound = staging.bind(version);
  if (!bound) {
    return Unexpected<Error>{bound.error()};
  }
  auto result = gate != nullptr ? directory(target, *gate, stop) : image(target, stop);
  if (!result && result.error().code == Errc::invalid_argument) {
    const auto discarded = finish(version, std::nullopt);
    if (!discarded) {
      return Unexpected<Error>{discarded.error()};
    }
  }
  return result;
}

Expected<StageOutcome> Downloader::Impl::stage(const update::ChannelTarget& target,
                                               ManifestGate* gate,
                                               const std::stop_token& stop) try {
  registration_stopped = false;
  if (!backoff.may_attempt()) {
    return StageOutcome{.status = StageStatus::waiting_backoff};
  }
  const auto lock = staging.lock();
  if (!lock) {
    if (lock.error().code == Errc::io_failed) {
      backoff.record_failure();
    }
    return Unexpected<Error>{lock.error()};
  }
  auto result = stage_locked(target, gate, stop);
  if (result) {
    return result;
  }
  if (registration_stopped) {
    return result.error().code == Errc::busy || result.error().code == Errc::edge_not_active
               ? Expected<StageOutcome>{StageOutcome{.status = StageStatus::not_in_service}}
               : result;
  }
  if (stop.stop_requested() && result.error().code == Errc::busy) {
    return StageOutcome{.status = StageStatus::stopped};
  }
  if (result.error().code != Errc::invalid_argument) {
    backoff.record_failure();
  }
  return result;
} catch (const std::bad_alloc&) {
  throw;
} catch (...) {
  backoff.record_failure();
  return make_error(Errc::io_failed, "could not stage update download");
}

Downloader::Downloader(HttpTransport& http, const DownloadEndpoint& endpoint, StagingArea& staging,
                       RegistrationGate& registration, Backoff& backoff, state::StateStore& state,
                       const Clock& clock)
    : impl_{std::make_unique<Impl>(Impl{.http = http,
                                        .endpoint = endpoint,
                                        .staging = staging,
                                        .registration = registration,
                                        .backoff = backoff,
                                        .store = state,
                                        .clock = clock,
                                        .refetch_at = {},
                                        .pending_write = std::nullopt})} {}

Downloader::~Downloader() = default;

Expected<StageOutcome> Downloader::stage_directory_target(const update::ChannelTarget& target,
                                                          ManifestGate& gate,
                                                          const std::stop_token& stop) {
  return impl_->stage(target, &gate, stop);
}

Expected<StageOutcome> Downloader::stage_image_target(const update::ChannelTarget& target,
                                                      const std::stop_token& stop) {
  return impl_->stage(target, nullptr, stop);
}

Expected<Done> Downloader::discard(const update::ChannelTarget& target) {
  const auto lock = impl_->staging.lock();
  if (!lock) {
    return Unexpected<Error>{lock.error()};
  }
  const auto pending = impl_->recover(target.channel);
  if (!pending) {
    return Unexpected<Error>{pending.error()};
  }
  if (pending.value()) {
    return make_error(Errc::busy, "a terminal download is awaiting handoff");
  }
  const auto result = impl_->finish(identity(target), std::nullopt);
  return result ? Expected<Done>{Done{}} : Unexpected<Error>{result.error()};
}

Expected<std::optional<TerminalDownload>> Downloader::recover_terminal(std::string_view channel) {
  const auto lock = impl_->staging.lock();
  if (!lock) {
    return Unexpected<Error>{lock.error()};
  }
  return impl_->recover(channel);
}

Expected<Done> Downloader::accept_terminal(const TerminalDownload& terminal,
                                           const TerminalCommit& commit) {
  if (!commit) {
    return make_error(Errc::invalid_argument, "missing terminal result callback");
  }
  const auto lock = impl_->staging.lock();
  if (!lock) {
    return Unexpected<Error>{lock.error()};
  }
  const auto pending = impl_->recover(terminal.version.channel);
  if (!pending) {
    return Unexpected<Error>{pending.error()};
  }
  if (!pending.value()) {
    return Done{};
  }
  if (pending.value()->revision != terminal.revision) {
    return Done{};
  }
  if (*pending.value() != terminal) {
    return make_error(Errc::invalid_argument, "terminal download does not match");
  }
  return detail::consume_pending_download(impl_->store,
                                          {.version = terminal.version,
                                           .code = terminal.code,
                                           .path = terminal.path,
                                           .revision = terminal.revision},
                                          commit);
}

}  // namespace phm::runtime::download
