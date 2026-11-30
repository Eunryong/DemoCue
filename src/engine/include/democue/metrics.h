#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

#include "democue/session_clock.h"

namespace democue {

// Fixed 1 ms buckets from 0 to 2000 ms plus one overflow bucket, so percentiles need no allocation
// (design.md 5.9).
inline constexpr std::int64_t kLatencyRangeMs = 2000;
inline constexpr std::size_t kLatencyBuckets = kLatencyRangeMs + 1;
using LatencyCounts = std::array<std::uint64_t, kLatencyBuckets>;

// Milliseconds as bucket upper edges, so a reported value is never below the true one. The overflow
// bucket reports kLatencyRangeMs. Matches the LatencyStats type of design.md 8.10.
struct LatencyStats {
  std::int64_t p50 = 0;
  std::int64_t p95 = 0;
  std::int64_t max = 0;
  std::uint64_t count = 0;
};

// Lock-free latency histogram: one thread records, the metrics thread reads (design.md 4.5).
class LatencyHistogram {
 public:
  // Adds one sample.
  void record(SessionTime elapsed);

  // Snapshot of the cumulative bucket counts.
  [[nodiscard]] LatencyCounts counts() const;

 private:
  std::array<std::atomic<std::uint64_t>, kLatencyBuckets> buckets_{};
};

// Nearest-rank p50/p95 and max of the samples recorded between two snapshots.
LatencyStats latency_stats(const LatencyCounts& now, const LatencyCounts& before);

// One metrics.jsonl line per second (design.md 9.5).
inline constexpr SessionTime kMetricsInterval = std::chrono::seconds{1};

// The first multiple of kMetricsInterval after `now`. After a stall such as a host sleep the missed
// lines are skipped, not written in a burst that would skew per-second rates.
SessionTime next_metrics_tick(SessionTime now);

// Counters written by the pipeline threads and read by the metrics thread without locks
// (design.md 4.5, 9.3, 9.5).
struct PipelineMetrics {
  std::atomic<std::uint64_t> frames_in{0};
  std::atomic<std::uint64_t> frames_processed{0};
  std::atomic<std::uint64_t> frames_dropped_queue_full{0};
  std::atomic<std::uint64_t> log_dropped{0};
  std::atomic<std::uint64_t> ocr_dropped_queue_full{0};
  std::atomic<std::uint64_t> ocr_dropped_superseded{0};
  std::atomic<std::uint64_t> audio_dropped_samples{0};
  std::atomic<std::uint64_t> asr_partial_skipped{0};
  std::atomic<std::uint64_t> asr_audio_skipped_ms{0};
  // Media time reached, for summary.json media_end_ms: written by T1 and T4 respectively.
  std::atomic<std::int64_t> last_frame_ms{0};
  std::atomic<std::int64_t> audio_end_ms{0};
  // T2's motion level after each frame (design.md 8.4 motion_level), sampled by T7.
  std::atomic<float> motion_level{0};
  LatencyHistogram vision;       // T2 processing time per frame
  LatencyHistogram decode_late;  // T1 behind the presentation schedule, file playback only
  LatencyHistogram audio_late;   // T4 behind the playback schedule, file playback only
};

}  // namespace democue
