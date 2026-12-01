// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/update/service_notifier.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <iterator>
#include <system_error>
#include <utility>

namespace phm::runtime::update {
namespace {

constexpr auto address_capacity = sizeof(sockaddr_un::sun_path);

Unexpected<Error> socket_error(std::string_view operation, int error) {
  return make_error(Errc::io_failed,
                    std::string{operation} + ": " + std::generic_category().message(error));
}

bool is_valid_address(std::string_view address) {
  if (address.empty() || address.find('\0') != std::string_view::npos) {
    return false;
  }
  if (address.starts_with('@')) {
#ifdef __linux__
    return address.size() > 1 && address.size() <= address_capacity;
#else
    return false;
#endif
  }
  return address.size() < address_capacity;
}

}  // namespace

Expected<Done> NullNotifier::notify(std::string_view /*message*/) { return Done{}; }

std::optional<std::chrono::microseconds> NullNotifier::watchdog_period() const {
  return std::nullopt;
}

NotifySocket::NotifySocket(int fd, std::string address,
                           std::optional<std::chrono::microseconds> period)
    : fd_{fd}, address_{std::move(address)}, period_{period} {}

Expected<std::unique_ptr<NotifySocket>> NotifySocket::open(
    std::string address, std::optional<std::chrono::microseconds> watchdog_period) {
  if (!is_valid_address(address)) {
    return make_error(Errc::invalid_argument, "invalid notification socket address");
  }
  // Allocate the owner before opening the descriptor.
  auto notifier =
      std::unique_ptr<NotifySocket>{new NotifySocket{-1, std::move(address), watchdog_period}};
#ifdef __linux__
  notifier->fd_ = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
#else
  notifier->fd_ = ::socket(AF_UNIX, SOCK_DGRAM, 0);
#endif
  if (notifier->fd_ < 0) {
    return socket_error("socket", errno);
  }
#ifndef __linux__
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX fcntl.
  if (::fcntl(notifier->fd_, F_SETFD, FD_CLOEXEC) < 0) {
    return socket_error("fcntl", errno);
  }
#endif
  return notifier;
}

NotifySocket::~NotifySocket() {
  if (fd_ >= 0) {
    ::close(fd_);
  }
}

Expected<Done> NotifySocket::notify(std::string_view message) {
  sockaddr_un endpoint{};
  endpoint.sun_family = AF_UNIX;
  std::ranges::copy(address_, std::begin(endpoint.sun_path));
  const bool abstract = address_.starts_with('@');
  if (abstract) {
    endpoint.sun_path[0] = '\0';
  }
  const auto size = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + address_.size() +
                                           (abstract ? 0 : 1));
#ifdef __APPLE__
  endpoint.sun_len = static_cast<unsigned char>(size);
#endif
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const auto* address = reinterpret_cast<const sockaddr*>(&endpoint);
  while (true) {
    const auto sent = ::sendto(fd_, message.data(), message.size(), MSG_DONTWAIT, address, size);
    if (sent < 0) {
      if (errno == EINTR) {
        continue;
      }
      return socket_error("sendto", errno);
    }
    if (static_cast<std::size_t>(sent) != message.size()) {
      return make_error(Errc::io_failed, "incomplete notification datagram");
    }
    return Done{};
  }
}

std::optional<std::chrono::microseconds> NotifySocket::watchdog_period() const { return period_; }

}  // namespace phm::runtime::update
