#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

#include "democue/metrics.h"
#include "democue/session_clock.h"
#include "democue/vision.h"

namespace democue {

// Log queue size (design.md 9.2).
inline constexpr std::size_t kSessionLogCapacity = 4096;

// The session log directory (design.md 9.5): metrics.jsonl once a second, scenes.jsonl per scene
// event and summary.json at the end. T2 only queues events; the metrics thread writes everything,
// so disk I/O stays off the processing threads (design.md 4.1 T6, T7).
class SessionLog {
 public:
  // Creates `dir` and opens the log files. Throws std::runtime_error if they cannot be written.
  SessionLog(const std::filesystem::path& dir, PipelineMetrics& metrics);

  // Queues an event for scenes.jsonl without waiting. When the queue is full the event is dropped
  // and counted in metrics.log_dropped.
  void record(const SceneEvent& event);

  // Writes the queued events and one metrics.jsonl line for the time since the previous line.
  // Throws std::runtime_error on a write failure.
  void write_metrics(SessionTime now, std::size_t frame_queue_depth);

  // Writes summary.json: totals and whole-session latency, the fields of the design.md 8.3 `stop`
  // response that stage 2 has. Throws std::runtime_error on a write failure.
  void write_summary(SessionTime now) const;

 private:
  void write_events();

  std::filesystem::path dir_;
  PipelineMetrics& metrics_;
  std::ofstream metrics_file_;
  std::ofstream scenes_file_;
  // Guards pending_.
  std::mutex pending_mutex_;
  std::vector<SceneEvent> pending_;  // capacity reserved, so record never allocates
  std::vector<SceneEvent> writing_;
  // Values at the previous metrics line; touched only by the writing thread.
  SessionTime last_time_{0};
  std::uint64_t last_in_ = 0;
  std::uint64_t last_processed_ = 0;
  LatencyCounts last_vision_{};
  LatencyCounts last_decode_late_{};
};

}  // namespace democue
