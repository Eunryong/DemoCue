#include "democue/metrics.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

#include "democue/session_clock.h"

namespace democue {

namespace {

constexpr std::uint64_t kP50 = 50;
constexpr std::uint64_t kP95 = 95;
constexpr std::uint64_t kPercent = 100;

std::int64_t upper_edge_ms(std::size_t bucket) {
  return std::min(static_cast<std::int64_t>(bucket) + 1, kLatencyRangeMs);
}

std::size_t bucket_of_rank(const LatencyCounts& counts, std::uint64_t rank) {
  std::uint64_t seen = 0;
  for (std::size_t b = 0; b < counts.size(); ++b) {
    seen += counts.at(b);
    if (seen >= rank) {
      return b;
    }
  }
  return counts.size() - 1;
}

}  // namespace

void LatencyHistogram::record(SessionTime elapsed) {
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
  const auto bucket = static_cast<std::size_t>(std::clamp<std::int64_t>(ms, 0, kLatencyRangeMs));
  buckets_.at(bucket).fetch_add(1, std::memory_order_relaxed);
}

LatencyCounts LatencyHistogram::counts() const {
  LatencyCounts out{};
  for (std::size_t b = 0; b < out.size(); ++b) {
    out.at(b) = buckets_.at(b).load(std::memory_order_relaxed);
  }
  return out;
}

LatencyStats latency_stats(const LatencyCounts& now, const LatencyCounts& before) {
  LatencyCounts interval{};
  std::uint64_t count = 0;
  std::size_t last = 0;
  for (std::size_t b = 0; b < interval.size(); ++b) {
    interval.at(b) = now.at(b) - before.at(b);
    count += interval.at(b);
    if (interval.at(b) > 0) {
      last = b;
    }
  }
  if (count == 0) {
    return {};
  }
  // Nearest rank: ceil(p / 100 * count).
  const auto rank = [&](std::uint64_t p) { return ((p * count) + kPercent - 1) / kPercent; };
  return {
      .p50 = upper_edge_ms(bucket_of_rank(interval, rank(kP50))),
      .p95 = upper_edge_ms(bucket_of_rank(interval, rank(kP95))),
      .max = upper_edge_ms(last),
      .count = count,
  };
}

SessionTime next_metrics_tick(SessionTime now) {
  return ((now / kMetricsInterval) + 1) * kMetricsInterval;
}

}  // namespace democue
