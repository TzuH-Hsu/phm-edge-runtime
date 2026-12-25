// SPDX-License-Identifier: Apache-2.0
#include "support/download_registration.hpp"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <phm/runtime/download/registration.hpp>
#include <string_view>

namespace phm::runtime::download {
namespace {

using DownloadRegistration = test::DownloadRegistrationFixture;

std::filesystem::path fixtures() {
  return std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / "download" / "registration";
}

struct RegistrationExample {
  std::string_view name;
  RegistrationState status;
  bool allowed;
};

void expect_status(const RegistrationExample& example) {
  const auto result = RegistrationCacheFile{fixtures() / example.name}.read();
  ASSERT_TRUE(result) << example.name;
  EXPECT_EQ(result.value().status, example.status);
  EXPECT_EQ(result.value().in_service(), example.allowed);
}

TEST(DownloadRegistrationFile, AcceptsOnlyActiveWithoutStopReason) {
  constexpr std::array examples{
      RegistrationExample{
          .name = "active.json", .status = RegistrationState::active, .allowed = true},
      RegistrationExample{
          .name = "active_with_reason.json", .status = RegistrationState::active, .allowed = false},
      RegistrationExample{
          .name = "pending.json", .status = RegistrationState::pending, .allowed = false},
      RegistrationExample{
          .name = "retired.json", .status = RegistrationState::retired, .allowed = false},
      RegistrationExample{
          .name = "old_format_active.json", .status = RegistrationState::active, .allowed = true},
      RegistrationExample{.name = "old_format_retired.json",
                          .status = RegistrationState::retired,
                          .allowed = false},
      RegistrationExample{
          .name = "unknown_member.json", .status = RegistrationState::active, .allowed = true}};
  for (const auto& example : examples) {
    expect_status(example);
  }
  const auto active = RegistrationCacheFile{fixtures() / "active.json"}.read();
  ASSERT_TRUE(active);
  EXPECT_EQ(active.value().last_registered_at, parse_wall_time("2026-01-01T00:00:00.000Z"));
}

TEST(DownloadRegistrationFile, RejectsMalformedCacheContents) {
  constexpr std::array bad_names{"bad_status.json", "bad_time.json", "not_json.txt"};
  for (const auto* name : bad_names) {
    const auto result = RegistrationCacheFile{fixtures() / name}.read();
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::parse_failed);
  }
}

TEST(DownloadRegistrationFile, ReportsMissingOrNonRegularCachePath) {
  const auto missing = RegistrationCacheFile{fixtures() / "missing.json"}.read();
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, Errc::not_found);
  const auto directory = RegistrationCacheFile{fixtures()}.read();
  ASSERT_FALSE(directory);
  EXPECT_EQ(directory.error().code, Errc::io_failed);
}

TEST_F(DownloadRegistration, ReloadsCacheAndValidatesAnyKnownMember) {
  RegistrationCacheFile source{cache_path()};
  cache(R"({"status":"active","stop_reason":"maintenance"})");
  EXPECT_FALSE(source.read().value().in_service());
  cache(R"({"status":"active","stop_reason":17})");
  EXPECT_EQ(source.read().error().code, Errc::parse_failed);
  cache(R"({"status":"active","last_registered_at":false})");
  EXPECT_EQ(source.read().error().code, Errc::parse_failed);
  cache(R"({"status":"active"})");
  EXPECT_TRUE(source.read().value().in_service());
}

TEST_F(DownloadRegistration, TimestampBaselineSurvivesRestartAndRequiresDistinctNonNullValue) {
  cache(test::active_cache);
  RegistrationCacheFile source{cache_path()};
  {
    const auto state = open_store();
    ASSERT_TRUE(state);
    RegistrationGate gate{source, *state.value()};
    EXPECT_TRUE(gate.check().value());
    ASSERT_TRUE(gate.deny());
  }
  const auto state = open_store();
  ASSERT_TRUE(state);
  RegistrationGate gate{source, *state.value()};
  cache(
      R"({"status":"active","stop_reason":null,"last_registered_at":"2026-01-01T00:00:00.000Z","note":"changed"})");
  EXPECT_FALSE(gate.check().value());
  cache(R"({"status":"active","stop_reason":null,"last_registered_at":null})");
  EXPECT_FALSE(gate.check().value());
  cache(
      R"({"status":"active","stop_reason":"maintenance","last_registered_at":"2025-01-01T00:00:00.000Z"})");
  EXPECT_FALSE(gate.check().value());
  cache(test::renewed_cache);
  EXPECT_TRUE(gate.check().value());
  const auto reopened = open_store();
  ASSERT_TRUE(reopened);
  EXPECT_TRUE((RegistrationGate{source, *reopened.value()}.check().value()));
}

TEST_F(DownloadRegistration, LegacyBaselineRequiresContentChangeEvenAfterRestart) {
  constexpr auto legacy = R"({"status":"active"})";
  cache(legacy);
  RegistrationCacheFile source{cache_path()};
  {
    const auto state = open_store();
    ASSERT_TRUE(state);
    RegistrationGate gate{source, *state.value()};
    ASSERT_TRUE(gate.deny());
  }
  const auto state = open_store();
  ASSERT_TRUE(state);
  RegistrationGate gate{source, *state.value()};
  cache(legacy);
  EXPECT_FALSE(gate.check().value());
  cache(R"({"status":"retired"})");
  EXPECT_FALSE(gate.check().value());
  cache(test::active_cache);
  EXPECT_TRUE(gate.check().value());
}

TEST_F(DownloadRegistration, MissingDenialCacheFallsBackToLastValidSnapshot) {
  cache(test::active_cache);
  RegistrationCacheFile source{cache_path()};
  const auto state = open_store();
  ASSERT_TRUE(state);
  RegistrationGate gate{source, *state.value()};
  EXPECT_TRUE(gate.check().value());
  cache("invalid");
  ASSERT_TRUE(gate.deny());
  cache(test::active_cache);
  EXPECT_FALSE(gate.check().value());
  cache(test::renewed_cache);
  EXPECT_TRUE(gate.check().value());
}

TEST_F(DownloadRegistration, FirstValidCacheBecomesBaselineIfNoneWasAvailableAtDenial) {
  RegistrationCacheFile source{cache_path()};
  {
    const auto state = open_store();
    ASSERT_TRUE(state);
    RegistrationGate gate{source, *state.value()};
    ASSERT_TRUE(gate.deny());
  }
  const auto state = open_store();
  ASSERT_TRUE(state);
  RegistrationGate gate{source, *state.value()};
  EXPECT_EQ(gate.check().error().code, Errc::not_found);
  cache(test::active_cache);
  EXPECT_FALSE(gate.check().value());
  EXPECT_FALSE(gate.check().value());
  cache(test::renewed_cache);
  EXPECT_TRUE(gate.check().value());
}

TEST_F(DownloadRegistration, FailedLatchWriteKeepsRequestsBlockedUntilCommitted) {
  cache(test::active_cache);
  RegistrationCacheFile source{cache_path()};
  const auto state = open_store();
  ASSERT_TRUE(state);
  RegistrationGate gate{source, *state.value()};
  {
    const auto lock =
        state::StateFileLock::acquire(state_options().state_file, state_options().lock_timeout);
    ASSERT_TRUE(lock);
    const auto denied = gate.deny();
    ASSERT_FALSE(denied);
    EXPECT_EQ(denied.error().code, Errc::busy);
    const auto eligible = gate.check();
    ASSERT_FALSE(eligible);
    EXPECT_EQ(eligible.error().code, Errc::busy);
  }
  const auto committed = gate.check();
  ASSERT_TRUE(committed);
  EXPECT_FALSE(committed.value());
  cache(test::renewed_cache);
  EXPECT_TRUE(gate.check().value());
}

}  // namespace
}  // namespace phm::runtime::download
