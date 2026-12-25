// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string_view>
#include <system_error>

#include "phm/runtime/download/registration.hpp"
#include "phm/runtime/state/state_store.hpp"
#include "support/fake_clock.hpp"

namespace phm::runtime::test {

class DownloadRegistrationFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    auto suffix = (std::filesystem::temp_directory_path() / "runtime-registration-XXXXXX").string();
    ASSERT_NE(::mkdtemp(suffix.data()), nullptr);
    directory_ = suffix;
    options_.state_file = directory_ / "state.json";
    options_.lock_timeout = std::chrono::milliseconds{1};
    options_.shipped_versions_file = directory_ / "shipped.json";
    std::ofstream shipped{options_.shipped_versions_file};
    shipped << R"({"format_version":1,"channels":{}})";
    shipped.close();
    ASSERT_TRUE(shipped);
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  [[nodiscard]] std::filesystem::path cache_path() const {
    return directory_ / "registration.json";
  }

  void cache(std::string_view contents) const {
    std::ofstream output{cache_path()};
    output << contents;
    output.close();
    ASSERT_TRUE(output);
  }

  [[nodiscard]] const state::StateStoreOptions& state_options() const { return options_; }

  [[nodiscard]] test::FakeClock& clock() { return clock_; }

  [[nodiscard]] Expected<std::unique_ptr<state::StateStore>> open_store() {
    return state::StateStore::open(options_, clock_);
  }

 private:
  std::filesystem::path directory_;
  state::StateStoreOptions options_;
  test::FakeClock clock_;
};

inline constexpr auto active_cache =
    R"({"status":"active","stop_reason":null,"last_registered_at":"2026-01-01T00:00:00.000Z"})";
inline constexpr auto renewed_cache =
    R"({"status":"active","stop_reason":null,"last_registered_at":"2025-01-01T00:00:00.000Z"})";

}  // namespace phm::runtime::test
