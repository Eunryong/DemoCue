#include "democue/protocol/time.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace {

namespace proto = democue::proto;
using std::chrono::milliseconds;

constexpr std::int64_t kTenThirtyEpochMs = 1795865410000;  // 2026-11-28T11:30:10.000Z
constexpr std::int64_t kLeapDayEpochMs = 1709251199999;    // 2024-02-29T23:59:59.999Z

proto::WallTime ten_thirty() { return proto::WallTime{milliseconds{kTenThirtyEpochMs}}; }

std::optional<proto::WallTime> wall(const std::string& text) {
  const auto parsed = proto::parse_time(text);
  const auto* wall = parsed ? std::get_if<proto::WallTime>(&*parsed) : nullptr;
  return wall != nullptr ? std::optional(*wall) : std::nullopt;
}

std::optional<std::int64_t> session_ms(const std::string& text) {
  const auto parsed = proto::parse_time(text);
  const auto* t = parsed ? std::get_if<proto::SessionMs>(&*parsed) : nullptr;
  return t != nullptr ? std::optional(t->t_ms) : std::nullopt;
}

TEST(TimeTest, SessionTimeIsMilliseconds) {
  EXPECT_EQ(session_ms("s:190350"), 190350);
  EXPECT_EQ(session_ms("s:0"), 0);
}

TEST(TimeTest, MalformedSessionTimeIsRejected) {
  for (const char* text :
       {"s:", "s:-5", "s:+5", "s:1.5", "s:12a", "S:5", "190350", "s:9223372036854775808"}) {
    EXPECT_FALSE(proto::parse_time(text)) << text;
  }
}

TEST(TimeTest, WallTimeIsUtcWithOptionalFraction) {
  EXPECT_EQ(wall("2026-11-28T11:30:10.000Z"), ten_thirty());
  EXPECT_EQ(wall("2026-11-28T11:30:10Z"), ten_thirty());
  EXPECT_EQ(wall("2026-11-28T11:30:10.5Z"), ten_thirty() + milliseconds{500});
  EXPECT_EQ(wall("2026-11-28T11:30:10.123456Z"), ten_thirty() + milliseconds{123});
  EXPECT_EQ(wall("2024-02-29T23:59:59.999Z"), proto::WallTime{milliseconds{kLeapDayEpochMs}});
}

TEST(TimeTest, MalformedWallTimeIsRejected) {
  for (const char* text : {
           "2026-11-28T11:30:10.000",          // no Z
           "2026-11-28T11:30:10.000z",         // lower-case z
           "2026-11-28 11:30:10Z",             // space for T
           "2026-11-28T11:30:10+09:00",        // offset, not UTC
           "2026-11-28T11:30:10.Z",            // empty fraction
           "2026-11-28T11:30:10.1234567890Z",  // finer than ns
           "2026-11-28T11:30:10.-12Z",
           "2026-02-30T00:00:00Z",
           "2026-13-01T00:00:00Z",
           "2026-11-28T24:00:00Z",
           "2026-11-28T11:60:00Z",
           "2026-11-28T11:30:60Z",
           "26-11-28T11:30:10Z",
           "",
       }) {
    EXPECT_FALSE(proto::parse_time(text)) << text;
  }
}

TEST(TimeTest, FormatWallRoundTripsParse) {
  for (const char* text :
       {"2026-11-28T11:30:10.000Z", "1970-01-01T00:00:00.000Z", "2024-02-29T23:59:59.999Z"}) {
    EXPECT_EQ(proto::format_wall(wall(text).value_or(proto::WallTime{})), text);
  }
  EXPECT_EQ(proto::format_wall(wall("2026-11-28T11:30:10.5Z").value_or(proto::WallTime{})),
            "2026-11-28T11:30:10.500Z");
}

TEST(TimeTest, WallClockAtSpeedOneIsAnOffset) {
  const proto::WallClock clock{.start = ten_thirty(), .speed = 1.0};
  EXPECT_EQ(proto::wall_of(clock, 190350), ten_thirty() + milliseconds{190350});
  EXPECT_EQ(proto::t_ms_of(clock, ten_thirty() + milliseconds{190350}), 190350);
  for (const std::int64_t t_ms : {0, 1, 999, 190351}) {
    EXPECT_EQ(proto::t_ms_of(clock, proto::wall_of(clock, t_ms)), t_ms);
  }
}

// At --speed 2 the file plays two media seconds per wall second.
TEST(TimeTest, WallClockAtSpeedTwoHalvesWallTime) {
  const proto::WallClock clock{.start = ten_thirty(), .speed = 2.0};
  EXPECT_EQ(proto::wall_of(clock, 190350), ten_thirty() + milliseconds{95175});
  EXPECT_EQ(proto::t_ms_of(clock, ten_thirty() + milliseconds{95175}), 190350);
  for (const auto offset :
       {milliseconds{0}, milliseconds{1}, milliseconds{95175}, milliseconds{3600001}}) {
    EXPECT_EQ(proto::wall_of(clock, proto::t_ms_of(clock, ten_thirty() + offset)),
              ten_thirty() + offset);
  }
  EXPECT_EQ(proto::t_ms_of(clock, ten_thirty() - milliseconds{10}), -20);
}

}  // namespace
