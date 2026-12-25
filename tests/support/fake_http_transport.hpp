// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "phm/runtime/download/http_transport.hpp"

namespace phm::runtime::test {

struct FakeHttpReply {
  download::HttpResponse head{.status = 200};
  // Defaults support partial aggregate initialization.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::string body{};
  std::optional<std::size_t> cut_after{};
  std::optional<Errc> error{};
  std::function<void()> before_head{};
  std::function<void()> after_prefix{};
  // NOLINTEND(readability-redundant-member-init)
};

class FakeHttpTransport final : public download::HttpTransport {
 public:
  void serve(std::string url, FakeHttpReply reply) {
    replies_[std::move(url)].push_back(std::move(reply));
  }

  [[nodiscard]] const std::vector<download::HttpRequest>& requests() const noexcept {
    return requests_;
  }

  [[nodiscard]] Expected<Done> get(const download::HttpRequest& request, download::ByteSink& sink,
                                   const download::ResponseHead& response_head,
                                   const download::Progress& progress,
                                   std::stop_token stop) override {
    requests_.push_back(request);
    const auto entry = replies_.find(request.url);
    if (entry == replies_.end() || entry->second.empty()) {
      return make_error(Errc::network_failed, "no scripted response");
    }
    auto reply = std::move(entry->second.front());
    entry->second.pop_front();
    if (reply.before_head) {
      reply.before_head();
    }
    if (const auto admitted = response_head(reply.head); !admitted) {
      return admitted;
    }
    return finish(reply, sink, progress, stop);
  }

 private:
  [[nodiscard]] static Expected<Done> finish(const FakeHttpReply& reply, download::ByteSink& sink,
                                             const download::Progress& progress,
                                             const std::stop_token& stop) {
    if (reply.head.status == 200 || reply.head.status == 206) {
      const auto count = std::min(reply.cut_after.value_or(reply.body.size()), reply.body.size());
      const auto body = std::as_bytes(std::span{reply.body.data(), count});
      if (!body.empty()) {
        if (const auto written = sink.write(body); !written) {
          return written;
        }
      }
    }
    if (reply.after_prefix) {
      reply.after_prefix();
    }
    if (stop.stop_requested()) {
      return make_error(Errc::busy, "test cancelled");
    }
    if (const auto continuing = progress(); !continuing) {
      return continuing;
    }
    if (reply.error) {
      return make_error(*reply.error, "scripted transport failure");
    }
    if (reply.cut_after) {
      return make_error(Errc::network_failed, "test link interrupted");
    }
    return Done{};
  }

  std::map<std::string, std::deque<FakeHttpReply>, std::less<>> replies_;
  std::vector<download::HttpRequest> requests_;
};

}  // namespace phm::runtime::test
