#include "democue/session_clock.h"

#include <chrono>
#include <thread>

namespace democue {

SessionTime SteadySessionClock::now() const {
  return std::chrono::duration_cast<SessionTime>(std::chrono::steady_clock::now() - start_);
}

void SteadySessionClock::sleep_until(SessionTime t) { std::this_thread::sleep_until(start_ + t); }

}  // namespace democue
