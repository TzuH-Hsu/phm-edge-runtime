// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <set>
#include <string_view>
#include <tuple>

#include "phm/runtime/channel_kind.hpp"
#include "phm/runtime/clock.hpp"
#include "phm/runtime/error.hpp"
#include "phm/runtime/result_code.hpp"
#include "phm/runtime/version.hpp"
#include "support/fake_clock.hpp"

namespace phm::runtime {
namespace {

TEST(Version, ComparesVersionPartsNumerically) {
  const auto low = Version::parse("1.9.0");
  const auto high = Version::parse("1.10.0");
  if (!low || !high) {
    FAIL() << "expected canonical version strings to parse";
  }
  EXPECT_LT(*low, *high);
  EXPECT_LT(*high, (Version{2, 0, 0}));
  EXPECT_LT(*high, (Version{1, 10, 1}));
  EXPECT_EQ(high->to_string(), "1.10.0");
}

TEST(Version, AcceptsThreeCanonicalUnsignedParts) {
  EXPECT_EQ(Version::parse("0.0.0"), Version{});
  EXPECT_EQ(Version{}.to_string(), "0.0.0");
  EXPECT_EQ(Version::parse("4294967295.0.1"),
            (Version{std::numeric_limits<std::uint32_t>::max(), 0, 1}));
}

TEST(Version, RejectsOtherSyntax) {
  for (const auto* text :
       {"4294967296.0.0", "1.2.3-rc.1", "1.2.3+build.5", "01.2.3", "1.02.3", "1.2.03", "1.2",
        "1.2.3.4", " 1.2.3", "+1.2.3", "-1.2.3", "1..3", "1.2.3 ", ""}) {
    EXPECT_FALSE(Version::parse(text)) << text;
  }
}

TEST(ResultCode, RoundTripsEveryWireName) {
  using enum ResultCode;
  constexpr std::array entries{
      std::pair{applied, "applied"},
      std::pair{confirmed, "confirmed"},
      std::pair{rejected_signature, "rejected_signature"},
      std::pair{rejected_channel, "rejected_channel"},
      std::pair{rejected_manifest, "rejected_manifest"},
      std::pair{rejected_hash, "rejected_hash"},
      std::pair{rejected_downgrade, "rejected_downgrade"},
      std::pair{rejected_blacklisted, "rejected_blacklisted"},
      std::pair{rejected_upgrade_path, "rejected_upgrade_path"},
      std::pair{rejected_incompatible, "rejected_incompatible"},
      std::pair{rolled_back_health, "rolled_back_health"},
      std::pair{rolled_back_boot, "rolled_back_boot"},
      std::pair{rolled_back_dependency, "rolled_back_dependency"},
      std::pair{rolled_back_manual, "rolled_back_manual"},
      std::pair{rolled_back_load, "rolled_back_load"},
      std::pair{rolled_back, "rolled_back"},
      std::pair{rejected_unavailable, "rejected_unavailable"},
  };
  std::set<std::string_view> names;
  for (const auto& [code, name] : entries) {
    const auto encoded = to_string(code);
    names.insert(encoded);
    EXPECT_EQ((std::tuple{encoded, parse_result_code(name), is_final(code)}),
              (std::tuple{std::string_view{name}, std::optional{code}, code != applied}));
  }
  EXPECT_EQ(names.size(), entries.size());
  EXPECT_FALSE(parse_result_code("rolled_back_frozen"));
}

TEST(ChannelKind, RoundTripsTheWireNames) {
  for (const auto& [kind, name] :
       {std::pair{ChannelKind::image, "image"}, std::pair{ChannelKind::application, "application"},
        std::pair{ChannelKind::model, "model"}}) {
    EXPECT_EQ(to_string(kind), name);
    EXPECT_EQ(parse_channel_kind(name), kind);
  }
  EXPECT_FALSE(parse_channel_kind("app"));
}

TEST(Error, CarriesTheCodeAndDiagnostic) {
  const Expected<Done> failed = make_error(Errc::io_failed, "read failed");
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code, Errc::io_failed);
  EXPECT_EQ(failed.error().message, "read failed");
  EXPECT_EQ(to_string(failed.error().code), "io_failed");
  EXPECT_TRUE(Expected<Done>{Done{}});
}

TEST(WallTime, RoundTripsStrictUtcMilliseconds) {
  using namespace std::chrono;
  EXPECT_EQ(format_wall_time(WallTime{milliseconds{1767225600000}}), "2026-01-01T00:00:00.000Z");
  EXPECT_EQ(parse_wall_time("2026-01-01T00:05:00.000Z"), WallTime{milliseconds{1767225900000}});
  EXPECT_EQ(format_wall_time(WallTime{milliseconds{-1}}), "1969-12-31T23:59:59.999Z");
  const auto leap_day = parse_wall_time("2024-02-29T23:59:59.123Z");
  if (!leap_day) {
    FAIL() << "expected leap day to parse";
  }
  EXPECT_EQ(format_wall_time(*leap_day), "2024-02-29T23:59:59.123Z");
}

TEST(WallTime, RejectsInvalidTimestampSyntaxAndDates) {
  for (const auto* text :
       {"2026-01-01T00:05:00Z", "2026-01-01T08:05:00.000+08:00", "2026-02-29T00:05:00.000Z",
        "2026-01-01T24:00:00.000Z", "2026-01-01T00:60:00.000Z", "2026-01-01T00:00:60.000Z",
        "2026-01-01T00:00:00.-01Z", "2026-01-01t00:00:00.000z"}) {
    EXPECT_FALSE(parse_wall_time(text)) << text;
  }
}

TEST(Clock, ProvidesWallAndSteadyTime) {
  using namespace std::chrono;
  const SystemClock clock;
  const auto before = steady_clock::now();
  EXPECT_GE(clock.steady_now(), before);
  const auto wall = clock.wall_now();
  EXPECT_LT(abs(wall - floor<milliseconds>(system_clock::now())), seconds{5});
  test::FakeClock fake;
  fake.advance(milliseconds{25});
  EXPECT_EQ(fake.wall_now(), WallTime{milliseconds{25}});
  EXPECT_EQ(fake.steady_now().time_since_epoch(), milliseconds{25});
}

}  // namespace
}  // namespace phm::runtime
