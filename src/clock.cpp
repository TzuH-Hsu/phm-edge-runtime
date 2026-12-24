// SPDX-License-Identifier: Apache-2.0
#include "phm/runtime/clock.hpp"

#include <array>
#include <cstdio>
#include <utility>

namespace phm::runtime {
namespace {

using namespace std::chrono;

constexpr auto first_day = sys_days{year{0} / January / 1};
constexpr auto end_day = sys_days{year{10000} / January / 1};
constexpr std::size_t timestamp_size = 24;

int parse_decimal(std::string_view text) {
  int value = 0;
  for (const char digit : text) {
    if (digit < '0' || digit > '9') {
      return -1;
    }
    value = (value * 10) + (digit - '0');
  }
  return value;
}

}  // namespace

WallTime SystemClock::wall_now() const {
  return time_point_cast<milliseconds>(system_clock::now());
}

steady_clock::time_point SystemClock::steady_now() const { return steady_clock::now(); }

std::string format_wall_time(WallTime time) {
  if (time < first_day || time >= end_day) {
    return {};
  }
  const auto midnight = floor<days>(time);
  const year_month_day date{midnight};
  const hh_mm_ss clock{time - midnight};
  std::array<char, timestamp_size + 1> buffer{};
  // Fixed format and bounded fields keep the timestamp independent of the locale.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  const int written = std::snprintf(
      buffer.data(), buffer.size(), "%04d-%02u-%02uT%02d:%02d:%02d.%03dZ",
      static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
      static_cast<unsigned>(date.day()), static_cast<int>(clock.hours().count()),
      static_cast<int>(clock.minutes().count()), static_cast<int>(clock.seconds().count()),
      static_cast<int>(clock.subseconds().count()));
  if (std::cmp_not_equal(written, timestamp_size)) {
    return {};
  }
  return std::string{buffer.data(), timestamp_size};
}

std::optional<WallTime> parse_wall_time(std::string_view text) {
  if (text.size() != timestamp_size || text.at(4) != '-' || text.at(7) != '-' ||
      text.at(10) != 'T' || text.at(13) != ':' || text.at(16) != ':' || text.at(19) != '.' ||
      text.back() != 'Z') {
    return std::nullopt;
  }
  const int year_number = parse_decimal(text.substr(0, 4));
  const int month_number = parse_decimal(text.substr(5, 2));
  const int day_number = parse_decimal(text.substr(8, 2));
  const int hour = parse_decimal(text.substr(11, 2));
  const int minute = parse_decimal(text.substr(14, 2));
  const int second = parse_decimal(text.substr(17, 2));
  const int millisecond = parse_decimal(text.substr(20, 3));
  if (year_number < 0 || month_number < 1 || day_number < 1 || hour < 0 || hour >= 24 ||
      minute < 0 || minute >= 60 || second < 0 || second >= 60 || millisecond < 0) {
    return std::nullopt;
  }
  const auto date = year{year_number} / month_number / day_number;
  if (!date.ok()) {
    return std::nullopt;
  }
  return sys_days{date} + hours{hour} + minutes{minute} + seconds{second} +
         milliseconds{millisecond};
}

}  // namespace phm::runtime
