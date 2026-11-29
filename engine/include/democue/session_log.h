#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <variant>
#include <vector>

#include "democue/compare/align.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr_worker.h"
#include "democue/session_clock.h"
#include "democue/speech.h"
#include "democue/vision.h"

namespace democue {

// Log queue size (design.md 9.2).
inline constexpr std::size_t kSessionLogCapacity = 4096;

// The session log directory (design.md 9.5): metrics.jsonl once a second, scenes.jsonl per scene
// event and OCR event, utterances.jsonl per partial or final utterance and summary.json at the
// end. T2, T3 and T5 only queue records; the metrics thread writes everything, so disk I/O stays
// off the processing threads (design.md 4.1 T6, T7).
class SessionLog {
 public:
  // Creates `dir` and opens the log files. Throws std::runtime_error if they cannot be written.
  // `policy` is the session's backpressure, as for the queues (design.md 9.7).
  SessionLog(const std::filesystem::path& dir, PipelineMetrics& metrics, Backpressure policy);

  // Queues an event for scenes.jsonl. Under kDropOldest, events from T2 (scene events, and drops
  // recorded by OcrRequestQueue on T2) never wait: when the writer holds the lock, the event is
  // dropped and counted in metrics.log_dropped. Under kBlock (offline) they wait for the lock, as
  // OCR results from T3 always do. A full queue drops and counts under either policy.
  void record(const SceneEvent& event);
  void record(OcrReady result);
  void record(const OcrDropped& drop);

  // Queues an utterance for utterances.jsonl. It has its own queue, so T5 never contends with T2.
  // When the queue is full the utterance is dropped and counted in metrics.log_dropped.
  void record(const Utterance& utterance);

  // Queues a comparison 1 result for alignments.jsonl, on the utterance queue (T5 writes both).
  void record(const compare::IntentAlignment& alignment);

  // Writes the queued events and one metrics.jsonl line for the time since the previous line.
  // Throws std::runtime_error on a write failure.
  void write_metrics(SessionTime now, std::size_t frame_queue_depth, std::size_t ocr_queue_depth);

  // Writes summary.json: totals and whole-session latency, the fields of the design.md 8.3 `stop`
  // response that stages 2 to 4 have, and media_end_ms, the later of the last frame time and the
  // end of the last audio block. Throws std::runtime_error on a write failure.
  void write_summary(SessionTime now) const;

 private:
  using Event = std::variant<SceneStart, SceneStable, OcrReady, OcrDropped>;
  using AsrRecord = std::variant<Utterance, compare::IntentAlignment>;

  void queue(Event event, bool may_wait);
  void write_events();
  void queue_asr(AsrRecord record);
  void write_asr_records();

  std::filesystem::path dir_;
  PipelineMetrics& metrics_;
  const Backpressure policy_;
  std::ofstream metrics_file_;
  std::ofstream scenes_file_;
  std::ofstream utterances_file_;
  std::ofstream alignments_file_;
  // Guards pending_.
  std::mutex pending_mutex_;
  std::vector<Event> pending_;  // capacity reserved, so record never allocates
  std::vector<Event> writing_;
  // Guards pending_asr_.
  std::mutex asr_mutex_;
  std::vector<AsrRecord> pending_asr_;
  std::vector<AsrRecord> writing_asr_;
  std::uint64_t finals_written_ = 0;  // touched only by the writing thread
  std::uint64_t partials_written_ = 0;
  // Values at the previous metrics line; touched only by the writing thread.
  SessionTime last_time_{0};
  std::uint64_t last_in_ = 0;
  std::uint64_t last_processed_ = 0;
  LatencyCounts last_vision_{};
  LatencyCounts last_decode_late_{};
  LatencyCounts last_audio_late_{};
};

}  // namespace democue
