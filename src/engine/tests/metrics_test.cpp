#include "democue/metrics.h"

#include <gtest/gtest.h>

#include <chrono>

namespace democue {
namespace {

using std::chrono::microseconds;

void record_n(LatencyHistogram& h, int n, microseconds each) {
  for (int i = 0; i < n; ++i) {
    h.record(each);
  }
}

TEST(LatencyHistogramTest, ReportsBucketUpperEdgesInMilliseconds) {
  constexpr int kFast = 95;
  constexpr int kSlow = 5;
  constexpr microseconds kFastTime{2'500};
  constexpr microseconds kSlowTime{10'500};
  LatencyHistogram h;
  record_n(h, kFast, kFastTime);
  record_n(h, kSlow, kSlowTime);
  const LatencyStats s = latency_stats(h.counts(), LatencyCounts{});
  EXPECT_EQ(s.count, 100U);
  EXPECT_EQ(s.p50, 3);
  EXPECT_EQ(s.p95, 3);
  EXPECT_EQ(s.max, 11);
}

TEST(LatencyHistogramTest, StatsCoverOnlySamplesSinceTheEarlierSnapshot) {
  constexpr microseconds kBefore{50'000};
  constexpr microseconds kShort{1'200};
  constexpr microseconds kLong{4'900};
  LatencyHistogram h;
  h.record(kBefore);
  const LatencyCounts before = h.counts();
  h.record(kShort);
  h.record(kLong);
  const LatencyStats s = latency_stats(h.counts(), before);
  EXPECT_EQ(s.count, 2U);
  EXPECT_EQ(s.p50, 2);
  EXPECT_EQ(s.max, 5);
}

TEST(LatencyHistogramTest, SamplesBeyondTheRangeLandInTheOverflowBucket) {
  constexpr std::chrono::seconds kHang{5};
  LatencyHistogram h;
  h.record(kHang);
  EXPECT_EQ(latency_stats(h.counts(), LatencyCounts{}).max, kLatencyRangeMs);
}

TEST(LatencyHistogramTest, NoSamplesGiveZeroStats) {
  const LatencyStats s = latency_stats(LatencyCounts{}, LatencyCounts{});
  EXPECT_EQ(s.count, 0U);
  EXPECT_EQ(s.p95, 0);
}

TEST(MetricsTickTest, NextTickIsTheFirstWholeSecondAfterNow) {
  using std::chrono::milliseconds;
  constexpr milliseconds kSecond{1000};
  EXPECT_EQ(next_metrics_tick(milliseconds{0}), kSecond);
  EXPECT_EQ(next_metrics_tick(milliseconds{999}), kSecond);
  EXPECT_EQ(next_metrics_tick(kSecond), 2 * kSecond);
}

TEST(MetricsTickTest, SecondsMissedDuringAStallAreSkipped) {
  using std::chrono::milliseconds;
  // The host slept from 36.2 s to 1038.3 s: the next line is at 1039 s, not at 37 s.
  constexpr milliseconds kAfterSleep{1038300};
  EXPECT_EQ(next_metrics_tick(kAfterSleep), milliseconds{1039000});
}

}  // namespace
}  // namespace democue
