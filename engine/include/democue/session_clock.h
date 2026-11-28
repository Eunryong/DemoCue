#pragma once

#include <chrono>

namespace democue {

// Time since the session started (design.md 2 `t_ms`), kept in microseconds so per-frame latency
// keeps its sub-millisecond part.
using SessionTime = std::chrono::microseconds;

// Abstract so tests can drive time without sleeping (CONTRIBUTING.md 5).
class SessionClock {
 public:
  SessionClock() = default;
  SessionClock(const SessionClock&) = delete;
  SessionClock& operator=(const SessionClock&) = delete;
  SessionClock(SessionClock&&) = delete;
  SessionClock& operator=(SessionClock&&) = delete;
  virtual ~SessionClock() = default;

  // Time elapsed since the session started.
  [[nodiscard]] virtual SessionTime now() const = 0;

  // Blocks the calling thread until now() reaches `t`.
  virtual void sleep_until(SessionTime t) = 0;
};

// Session time on std::chrono::steady_clock, starting at construction.
class SteadySessionClock final : public SessionClock {
 public:
  [[nodiscard]] SessionTime now() const override;
  void sleep_until(SessionTime t) override;

 private:
  std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

}  // namespace democue
