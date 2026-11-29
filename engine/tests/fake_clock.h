#pragma once

#include <algorithm>
#include <vector>

#include "democue/session_clock.h"

namespace democue::test {

// Time moves only when code under test sleeps; every requested wake-up is recorded.
class FakeClock final : public SessionClock {
 public:
  [[nodiscard]] SessionTime now() const override { return now_; }
  void sleep_until(SessionTime t) override {
    sleeps_.push_back(t);
    now_ = std::max(now_, t);
  }
  void advance(SessionTime d) { now_ += d; }
  [[nodiscard]] const std::vector<SessionTime>& sleeps() const { return sleeps_; }

 private:
  SessionTime now_{0};
  std::vector<SessionTime> sleeps_;
};

}  // namespace democue::test
