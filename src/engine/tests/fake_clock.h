#pragma once

#include <algorithm>
#include <atomic>
#include <semaphore>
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

// Each sleep parks the sleeping thread until the test opens the gate, so the test can act while a
// source thread waits at a known point.
class GatedClock final : public SessionClock {
 public:
  [[nodiscard]] SessionTime now() const override { return SessionTime(now_us_.load()); }
  void sleep_until(SessionTime t) override {
    asleep_.release();
    gate_.acquire();
    gate_.release();
    now_us_ = std::max(now_us_.load(), t.count());
  }
  void wait_until_asleep() { asleep_.acquire(); }
  void open() { gate_.release(); }

 private:
  std::atomic<SessionTime::rep> now_us_{0};
  std::counting_semaphore<> asleep_{0};
  std::binary_semaphore gate_{0};
};

}  // namespace democue::test
