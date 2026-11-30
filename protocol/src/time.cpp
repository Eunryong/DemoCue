#include "democue/protocol/time.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace democue::proto {

namespace {

namespace chrono = std::chrono;

// 'd' is a digit, any other character must match itself.
constexpr std::string_view kWallShape = "dddd-dd-ddTdd:dd:dd";
constexpr std::size_t kMaxFractionDigits = 9;  // nanoseconds, the finest a writer sends
constexpr std::size_t kMsDigits = 3;
constexpr int kBase = 10;

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool fits(std::string_view text, std::string_view shape) {
  if (text.size() != shape.size()) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (shape.at(i) == 'd' ? !is_digit(text.at(i)) : text.at(i) != shape.at(i)) {
      return false;
    }
  }
  return true;
}

// Digits only: from_chars alone would also take a sign.
std::optional<std::int64_t> number(std::string_view digits) {
  std::int64_t value = 0;
  if (digits.empty() || !std::ranges::all_of(digits, is_digit) ||
      std::from_chars(std::to_address(digits.begin()), std::to_address(digits.end()), value).ec !=
          std::errc{}) {
    return std::nullopt;
  }
  return value;
}

// A few characters already checked to be digits.
int digits_value(std::string_view digits) {
  int value = 0;
  for (const char c : digits) {
    value = (value * kBase) + (c - '0');
  }
  return value;
}

std::optional<chrono::milliseconds> fraction_ms(std::string_view fraction) {
  if (fraction.empty()) {
    return chrono::milliseconds{0};
  }
  const std::string_view digits = fraction.substr(1);
  if (fraction.front() != '.' || digits.empty() || digits.size() > kMaxFractionDigits ||
      !std::ranges::all_of(digits, is_digit)) {
    return std::nullopt;
  }
  std::string ms(digits.substr(0, kMsDigits));
  ms.resize(kMsDigits, '0');
  return chrono::milliseconds{digits_value(ms)};
}

std::optional<WallTime> parse_wall(std::string_view text) {
  if (!text.ends_with('Z') || !fits(text.substr(0, kWallShape.size()), kWallShape)) {
    return std::nullopt;
  }
  const auto ms = fraction_ms(text.substr(kWallShape.size(), text.size() - kWallShape.size() - 1));
  const chrono::year_month_day date{
      chrono::year{digits_value(text.substr(0, 4))},
      chrono::month{static_cast<unsigned>(digits_value(text.substr(5, 2)))},
      chrono::day{static_cast<unsigned>(digits_value(text.substr(8, 2)))}};
  const chrono::hours hour{digits_value(text.substr(11, 2))};
  const chrono::minutes minute{digits_value(text.substr(14, 2))};
  const chrono::seconds second{digits_value(text.substr(17, 2))};
  if (!ms || !date.ok() || hour >= chrono::days{1} || minute >= chrono::hours{1} ||
      second >= chrono::minutes{1}) {
    return std::nullopt;
  }
  return chrono::sys_days{date} + hour + minute + second + *ms;
}

}  // namespace

std::optional<TimeArg> parse_time(std::string_view text) {
  if (text.starts_with("s:")) {
    const auto t_ms = number(text.substr(2));
    return t_ms ? std::optional<TimeArg>(SessionMs{*t_ms}) : std::nullopt;
  }
  const auto wall = parse_wall(text);
  return wall ? std::optional<TimeArg>(*wall) : std::nullopt;
}

std::string format_wall(WallTime wall) {
  const auto day = chrono::floor<chrono::days>(wall);
  const chrono::year_month_day date{day};
  const chrono::hh_mm_ss time{wall - day};
  return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", static_cast<int>(date.year()),
                     static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                     time.hours().count(), time.minutes().count(), time.seconds().count(),
                     time.subseconds().count());
}

WallTime wall_of(const WallClock& clock, std::int64_t t_ms) {
  return clock.start + chrono::milliseconds{std::llround(static_cast<double>(t_ms) / clock.speed)};
}

std::int64_t t_ms_of(const WallClock& clock, WallTime wall) {
  return std::llround(static_cast<double>((wall - clock.start).count()) * clock.speed);
}

}  // namespace democue::proto
