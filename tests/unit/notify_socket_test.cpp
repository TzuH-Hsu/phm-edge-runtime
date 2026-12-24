// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "phm/runtime/update/service_notifier.hpp"

namespace phm::runtime::update {
namespace {

using namespace std::chrono_literals;

class ReceiveSocket : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string directory_template{"/tmp/phm-notify.XXXXXX"};
    const auto* directory = ::mkdtemp(directory_template.data());
    ASSERT_NE(directory, nullptr);
    directory_ = directory;
    path_ = (directory_ / "socket").string();
  }

  void TearDown() override {
    if (fd_ >= 0) {
      ::close(fd_);
    }
    if (!directory_.empty()) {
      std::error_code ignored;
      std::filesystem::remove_all(directory_, ignored);
    }
  }

  void bind_to(std::string_view address) {
    fd_ = ::socket(AF_UNIX, SOCK_DGRAM, 0);
    ASSERT_GE(fd_, 0);
    sockaddr_un endpoint{};
    endpoint.sun_family = AF_UNIX;
    ASSERT_LT(address.size(), sizeof(endpoint.sun_path));
    const bool abstract = address.starts_with('@');
    std::ranges::copy(address, std::begin(endpoint.sun_path));
    if (abstract) {
      endpoint.sun_path[0] = '\0';
    }
    const auto size = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + address.size() +
                                             (abstract ? 0 : 1));
#ifdef __APPLE__
    endpoint.sun_len = static_cast<unsigned char>(size);
#endif
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    ASSERT_EQ(::bind(fd_, reinterpret_cast<const sockaddr*>(&endpoint), size), 0);
    timeval timeout{.tv_sec = 1, .tv_usec = 0};
    ASSERT_EQ(::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)), 0);
  }

  void expect_message(std::string_view message) const {
    std::array<char, 64> bytes{};
    const auto size = ::recv(fd_, bytes.data(), bytes.size(), 0);
    ASSERT_EQ(size, static_cast<ssize_t>(message.size()));
    EXPECT_EQ(std::string_view(bytes.data(), static_cast<std::size_t>(size)), message);
  }

  [[nodiscard]] const std::string& path() const { return path_; }

 private:
  std::filesystem::path directory_;
  std::string path_;
  int fd_ = -1;
};

TEST_F(ReceiveSocket, SendsOneExactDatagram) {
  ASSERT_NO_FATAL_FAILURE(bind_to(path()));
  auto result = NotifySocket::open(path(), 60s);
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value()->watchdog_period(), 60s);
  ASSERT_TRUE(result.value()->notify("READY=1"));
  expect_message("READY=1");
}

#ifdef __linux__
TEST_F(ReceiveSocket, SupportsAbstractDatagramAddress) {
  const auto address = "@phm-test-" + std::to_string(::getpid());
  ASSERT_NO_FATAL_FAILURE(bind_to(address));
  auto result = NotifySocket::open(address, std::nullopt);
  ASSERT_TRUE(result);
  EXPECT_FALSE(result.value()->watchdog_period());
  ASSERT_TRUE(result.value()->notify("WATCHDOG=1"));
  expect_message("WATCHDOG=1");
}
#endif

TEST_F(ReceiveSocket, ReportsUnboundAddressOnSend) {
  auto result = NotifySocket::open(path(), std::nullopt);
  ASSERT_TRUE(result);
  const auto sent = result.value()->notify("WATCHDOG=1");
  ASSERT_FALSE(sent);
  EXPECT_EQ(sent.error().code, Errc::io_failed);
}

TEST(ServiceNotifier, NullNotifierDoesNotRequireSystemd) {
  NullNotifier notifier;
  EXPECT_FALSE(notifier.watchdog_period());
  EXPECT_TRUE(notifier.notify("STOPPING=1"));
}

TEST(ServiceNotifier, RejectsUnusableAddressesBeforeOpening) {
  EXPECT_FALSE(NotifySocket::open("", std::nullopt));
  EXPECT_FALSE(NotifySocket::open("@", std::nullopt));
  EXPECT_FALSE(NotifySocket::open(std::string(512, 'a'), std::nullopt));
}

}  // namespace
}  // namespace phm::runtime::update
