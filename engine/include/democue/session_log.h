#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <variant>
#include <vector>

#include "democue/metrics.h"
#include "democue/ocr_worker.h"
#include "democue/session_clock.h"
#include "democue/vision.h"

namespace democue {

// Log queue size (design.md 9.2).
inline constexpr std::size_t kSessionLogCapacity = 4096;

// The session log directory (design.md 9.5): metrics.jsonl once a second, scenes.jsonl per scene
// and OCR event and summary.json at the end. T2 and T3 only queue events; the metrics thread
// writes everything, so disk I/O stays off the processing threads (design.md 4.1 T6, T7).
class SessionLog {
 public:
  // Creates `dir` and opens the log files. Throws std::runtime_error if they cannot be written.
  SessionLog(const std::filesystem::path& dir, PipelineMetrics& metrics);

  // Queues an event for scenes.jsonl. Events from T2 (scene events, and drops recorded by
  // OcrRequestQueue on T2) never wait: when the queue is full or the writer holds the lock, the
  // event is dropped and counted in metrics.log_dropped. OCR results come from T3 and wait for the
  // lock, so only a full queue drops them.
  void record(const SceneEvent& event);
  void record(OcrReady result);
  void record(const OcrDropped& drop);

  // Writes the queued events and one metrics.jsonl line for the time since the previous line.
  // Throws std::runtime_error on a write failure.
  void write_metrics(SessionTime now, std::size_t frame_queue_depth, std::size_t ocr_queue_depth);

  // Writes summary.json: totals and whole-session latency, the fields of the design.md 8.3 `stop`
  // response that stages 2 and 3 have. Throws std::runtime_error on a write failure.
  void write_summary(SessionTime now) const;

 private:
  using Event = std::variant<SceneStart, SceneStable, OcrReady, OcrDropped>;

  void queue(Event event, bool may_wait);
  void write_events();

  std::filesystem::path dir_;
  PipelineMetrics& metrics_;
  std::ofstream metrics_file_;
  std::ofstream scenes_file_;
  // Guards pending_.
  std::mutex pending_mutex_;
  std::vector<Event> pending_;  // capacity reserved, so record never allocates
  std::vector<Event> writing_;
  // Values at the previous metrics line; touched only by the writing thread.
  SessionTime last_time_{0};
  std::uint64_t last_in_ = 0;
  std::uint64_t last_processed_ = 0;
  LatencyCounts last_vision_{};
  LatencyCounts last_decode_late_{};
  LatencyCounts last_audio_late_{};
};

}  // namespace democue
