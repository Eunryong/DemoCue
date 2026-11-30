#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace democue::proto {

using WallTime = std::chrono::sys_time<std::chrono::milliseconds>;

struct SessionMs {
  std::int64_t t_ms;
};

// A design.md 8.1 <time> argument: session time or UTC wall time.
using TimeArg = std::variant<SessionMs, WallTime>;

// "s:190350" or "2026-11-28T11:30:10.000Z" (fraction optional, truncated to ms); nullopt if
// malformed.
std::optional<TimeArg> parse_time(std::string_view text);

// "2026-11-28T11:30:10.000Z".
std::string format_wall(WallTime wall);

// Maps a live session's media time to wall time: the file plays `speed` media ms per wall ms.
struct WallClock {
  WallTime start;  // wall time of t_ms = 0
  double speed = 1.0;
};

// start + t_ms / speed, rounded to the nearest ms.
WallTime wall_of(const WallClock& clock, std::int64_t t_ms);

// The inverse of wall_of: (wall - start) * speed, rounded to the nearest ms.
std::int64_t t_ms_of(const WallClock& clock, WallTime wall);

}  // namespace democue::proto
