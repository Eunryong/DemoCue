#pragma once

namespace democue {

// The percentiles every latency figure reports (design.md 9.5 p50, p95), in percent.
inline constexpr int kP50 = 50;
inline constexpr int kP95 = 95;
inline constexpr int kPercent = 100;

// A double, so dividing an integer count of milliseconds by it never truncates.
inline constexpr double kMsPerSecond = 1000;

}  // namespace democue
