// SPDX-License-Identifier: Apache-2.0
#include "download/terminal.hpp"

#include <limits>
#include <nlohmann/json.hpp>

namespace phm::runtime::download::detail {
namespace {

using Json = nlohmann::json;
constexpr auto kPendingKey = "pending_download_terminal";

std::optional<ResultCode> rejection_code(const Json& value) {
  if (!value.is_string()) {
    return std::nullopt;
  }
  const auto& name = value.get_ref<const std::string&>();
  return name.starts_with("rejected_") ? parse_result_code(name) : std::nullopt;
}

Expected<std::optional<PendingDownload>> decode(const state::StateDocument& doc,
                                                std::string_view channel) {
  const auto record = doc.channels.find(channel);
  if (record == doc.channels.end()) {
    return make_error(Errc::not_found, "download channel is not configured");
  }
  const auto value = record->second.unknown.find(kPendingKey);
  if (value == record->second.unknown.end()) {
    return std::optional<PendingDownload>{};
  }
  const auto json = Json::parse(value->second, nullptr, false);
  if (!json.is_object() || !json.contains("artifact_id") || !json.at("artifact_id").is_string() ||
      !json.contains("version") || !json.at("version").is_string() || !json.contains("revision") ||
      !json.at("revision").is_number_unsigned() || !json.contains("path") ||
      !json.at("path").is_string() || !json.contains("code")) {
    return make_error(Errc::parse_failed, "invalid pending download state");
  }
  const auto version = Version::parse(json.at("version").get_ref<const std::string&>());
  const auto& artifact = json.at("artifact_id").get_ref<const std::string&>();
  const auto revision = json.at("revision").get<std::uint64_t>();
  const auto code = rejection_code(json.at("code"));
  if (!version || artifact.empty() || revision == 0 || revision > doc.revision ||
      (!json.at("code").is_null() && !code)) {
    return make_error(Errc::parse_failed, "invalid pending download identity");
  }
  return std::optional{PendingDownload{
      .version = {.channel = std::string{channel}, .version = *version, .artifact_id = artifact},
      .code = code,
      .path = json.at("path").get<std::string>(),
      .revision = revision}};
}

void clear_target(state::ChannelRecord& record, const StagedVersion& identity) {
  if ((record.state == state::ChannelState::downloading ||
       record.state == state::ChannelState::verifying) &&
      record.target == identity.version && record.target_artifact_id == identity.artifact_id) {
    record.target.reset();
    record.target_artifact_id.reset();
    record.state = state::ChannelState::confirmed;
  }
}

}  // namespace

Expected<std::optional<PendingDownload>> pending_download(state::StateStore& store,
                                                          std::string_view channel) {
  auto document = store.update([](const state::StateDocument& doc) { return doc; });
  if (!document) {
    return Unexpected<Error>{document.error()};
  }
  return decode(document.value(), channel);
}

Expected<Done> save_pending_download(state::StateStore& store, const StagedVersion& version,
                                     std::optional<ResultCode> code, std::string_view path) {
  const auto changed =
      store.update([&](const state::StateDocument& doc) -> Expected<state::StateDocument> {
        const auto pending = decode(doc, version.channel);
        if (!pending) {
          return Unexpected<Error>{pending.error()};
        }
        if (const auto& existing = pending.value()) {
          if (existing->version == version && existing->code == code && existing->path == path) {
            return doc;
          }
          return make_error(Errc::busy, "a terminal download is awaiting handoff");
        }
        if (doc.revision == std::numeric_limits<std::uint64_t>::max()) {
          return make_error(Errc::io_failed, "download revision exhausted");
        }
        const Json json{{"artifact_id", version.artifact_id},
                        {"version", version.version.to_string()},
                        {"code", code ? Json(to_string(*code)) : Json(nullptr)},
                        {"path", path},
                        {"revision", doc.revision + 1}};
        auto next = doc;
        next.channels.at(version.channel).unknown.emplace(kPendingKey, json.dump());
        return next;
      });
  return changed ? Expected<Done>{Done{}} : Unexpected<Error>{changed.error()};
}

Expected<Done> consume_pending_download(state::StateStore& store, const PendingDownload& pending,
                                        const TerminalCommit& commit) {
  const auto changed =
      store.update([&](const state::StateDocument& doc) -> Expected<state::StateDocument> {
        const auto current = decode(doc, pending.version.channel);
        if (!current) {
          return Unexpected<Error>{current.error()};
        }
        if (!current.value() || current.value()->revision != pending.revision) {
          return doc;
        }
        if (current.value()->version != pending.version || current.value()->code != pending.code ||
            current.value()->path != pending.path) {
          return make_error(Errc::invalid_argument, "terminal download does not match");
        }
        auto next = pending.code ? commit(doc, {.version = pending.version,
                                                .code = *pending.code,
                                                .path = pending.path,
                                                .revision = pending.revision})
                                 : Expected<state::StateDocument>{doc};
        if (!next) {
          return next;
        }
        const auto channel = next.value().channels.find(pending.version.channel);
        if (channel == next.value().channels.end()) {
          return make_error(Errc::invalid_argument, "result callback removed download channel");
        }
        auto& record = channel->second;
        clear_target(record, pending.version);
        record.unknown.erase(kPendingKey);
        return next;
      });
  return changed ? Expected<Done>{Done{}} : Unexpected<Error>{changed.error()};
}

}  // namespace phm::runtime::download::detail
