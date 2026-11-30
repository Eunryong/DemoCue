#include "live.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ratio>
#include <variant>

#include "democue/protocol/time.h"

namespace democue::daemon {

namespace {

using Ms = std::chrono::duration<double, std::milli>;

}  // namespace

std::int64_t Live::now_ms() const {
  return std::llround(std::chrono::duration_cast<Ms>(clock.now()).count() * wall.speed);
}

std::int64_t media_ms(const proto::TimeArg& time, const proto::WallClock& wall) {
  if (const auto* session = std::get_if<proto::SessionMs>(&time)) {
    return session->t_ms;
  }
  return proto::t_ms_of(wall, std::get<proto::WallTime>(time));
}

std::chrono::steady_clock::time_point wake_at(const Live& live, const Recheck& recheck,
                                              std::int64_t now_ms,
                                              std::chrono::steady_clock::time_point deadline) {
  if (!recheck.at_ms) {
    return deadline;
  }
  const Ms wall_wait{static_cast<double>(*recheck.at_ms - now_ms) / live.wall.speed};
  const auto wake = std::chrono::steady_clock::now() +
                    std::chrono::ceil<std::chrono::steady_clock::duration>(wall_wait);
  return std::min(deadline, wake);
}

}  // namespace democue::daemon
