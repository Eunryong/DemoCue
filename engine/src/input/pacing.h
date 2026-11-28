#pragma once

#include <cmath>

#include "democue/metrics.h"
#include "democue/session_clock.h"

namespace democue {

// Shared by the file sources: holds the calling thread until the media time `due_ms` (already
// divided by the speed) and records how late it was, which is never a reason to drop (design.md
// 9.3).
inline void wait_for_due_time(double due_ms, SessionClock& clock, LatencyHistogram& late) {
  constexpr double kMicrosPerMilli = 1000;
  const SessionTime due(std::llround(due_ms * kMicrosPerMilli));
  if (clock.now() < due) {
    clock.sleep_until(due);
  }
  late.record(clock.now() - due);
}

}  // namespace democue
