#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr_worker.h"
#include "democue/session_clock.h"
#include "democue/speech.h"
#include "democue/vision.h"

namespace democue {

// Log queue size (design.md 9.2).
inline constexpr std::size_t kSessionLogCapacity = 4096;

// T5: speech began, at the VAD onset or, under continued speech, with the next utterance after a
// forced cut (design.md 5.8 speech_started).
struct SpeechStarted {
  std::int64_t utterance_id = 0;
  std::int64_t t_ms = 0;
};

// T5: speech ended, before the final decode starts (design.md 5.8 speech_ended).
struct SpeechEnded {
  std::int64_t utterance_id = 0;
  std::int64_t t_ms = 0;
};

// Everything the pipeline threads and the agent's checks queue, as one ordered stream that the
// journal writer (T7) writes to the event files and applies to the StateStore. Speech edges have no
// file: only the store reads them. Intents have only their file: the daemon keeps them.
using JournalEvent =
    std::variant<SceneStart, SceneStable, SceneMotion, OcrReady, OcrDropped, Utterance,
                 compare::IntentAlignment, SpeechStarted, SpeechEnded, compare::TimedIntent>;

// summary.json: whole-session totals and latency (design.md 8.3 `stop`, 9.5).
struct SessionSummary {
  struct Counts {
    std::uint64_t frames_in = 0;
    std::uint64_t frames_processed = 0;
    std::uint64_t frames_dropped = 0;
    std::uint64_t log_dropped = 0;
    std::uint64_t ocr_dropped_queue_full = 0;
    std::uint64_t ocr_dropped_superseded = 0;
    std::uint64_t audio_dropped_samples = 0;
    std::uint64_t utterances_final = 0;
    std::uint64_t utterances_partial = 0;
    std::uint64_t asr_partial_skipped = 0;
    std::uint64_t asr_audio_skipped_ms = 0;
  };
  struct Latency {
    LatencyStats vision;
    LatencyStats decode_late;
    LatencyStats audio_late;
  };
  std::int64_t duration_ms = 0;
  std::int64_t media_end_ms = 0;  // the later of the last frame time and the last audio block end
  // Playback rate, which maps media time to session time; nullopt is speed=max. Set by the engine.
  std::optional<double> speed;
  Counts counts;
  Latency latency_ms;
  // False for the counts so far of a stop that did not drain; summary.json waits for the drain.
  bool report_ready = true;
};

// The session log directory (design.md 9.5): metrics.jsonl once a second, scenes.jsonl per scene
// event and OCR event, utterances.jsonl per partial or final utterance, intents.jsonl per intent
// the agent registered or updated with check, and summary.json at the end. T2, T3 and T5 only queue
// records. The journal writer (T7) writes the events as soon as they are queued and the metrics
// thread (T6) writes metrics.jsonl, so disk I/O stays off the processing threads (design.md 4.1).
class SessionLog {
 public:
  // Creates `dir` and opens the log files. Throws std::runtime_error if they cannot be written.
  // `policy` is the session's backpressure, as for the queues (design.md 9.7).
  SessionLog(const std::filesystem::path& dir, PipelineMetrics& metrics, Backpressure policy);

  // Every record that queues an event wakes T7.

  // Queues an event for scenes.jsonl. Under kDropOldest, events from T2 (scene events, and drops
  // recorded by OcrRequestQueue on T2) never wait: when the writer holds the lock, the event is
  // dropped and counted in metrics.log_dropped. Under kBlock (offline) they wait for the lock, as
  // OCR results from T3 always do. A full queue drops and counts under either policy.
  void record(const SceneEvent& event);
  void record(const SceneMotion& motion);
  void record(OcrReady result);
  void record(const OcrDropped& drop);

  // Queues an utterance for utterances.jsonl. It has its own queue, so T5 never contends with T2.
  // When the queue is full the utterance is dropped and counted in metrics.log_dropped.
  void record(const Utterance& utterance);

  // Queues a comparison 1 result for alignments.jsonl, on the utterance queue (T5 writes both).
  void record(const compare::IntentAlignment& alignment);

  // Queues a speech edge on the utterance queue, for the StateStore only.
  void record(const SpeechStarted& started);
  void record(const SpeechEnded& ended);

  // Queues an intent for intents.jsonl, on the utterance queue; called by request threads. Returns
  // false, queuing nothing, once the log is closed (T7 may have written its last batch) or when the
  // queue is full.
  [[nodiscard]] bool record(const compare::TimedIntent& intent);

  // T7. Waits until an event was queued after the previous call returned, or the log was closed.
  // Returns false once closed: the next write_events is the last batch.
  bool wait_events();

  // T7. Writes every queued event to its file, flushes the files and returns the events in queue
  // order, valid until the next call. Throws std::runtime_error on a write failure.
  std::span<const JournalEvent> write_events();

  // Called once every producer has stopped; wakes T7 for its last batch.
  void close();

  // T6. Writes one metrics.jsonl line for the time since the previous line. Throws
  // std::runtime_error on a write failure.
  void write_metrics(SessionTime now, std::size_t frame_queue_depth, std::size_t ocr_queue_depth);

  // Totals and whole-session latency at `now`; final once T7 has written its last batch.
  [[nodiscard]] SessionSummary summary(SessionTime now) const;

  // Writes summary.json from a summary with report_ready. Throws std::runtime_error on a write
  // failure.
  void write_summary(const SessionSummary& summary) const;

 private:
  void queue(JournalEvent event, bool may_wait);
  bool queue_asr(JournalEvent record);
  void wake_writer();
  void write(const JournalEvent& event);

  std::filesystem::path dir_;
  PipelineMetrics& metrics_;
  const Backpressure policy_;
  std::ofstream metrics_file_;
  std::ofstream scenes_file_;
  std::ofstream utterances_file_;
  std::ofstream alignments_file_;
  std::ofstream intents_file_;
  // Guards pending_.
  std::mutex pending_mutex_;
  std::vector<JournalEvent> pending_;  // capacity reserved, so record never allocates
  // Guards pending_asr_.
  std::mutex asr_mutex_;
  std::vector<JournalEvent> pending_asr_;
  // Bumped after each queued event and on close; T7 waits on it, so producers never take a lock to
  // wake it and a wake-up cannot be lost.
  std::atomic<std::uint32_t> generation_{0};
  // Set once every producer has stopped.
  std::atomic<bool> closed_{false};
  // Touched only by T7.
  std::uint32_t seen_ = 0;
  std::vector<JournalEvent> writing_;
  std::vector<JournalEvent> writing_asr_;
  // Written by T7; summary() may read them while T7 still runs (a stop that did not drain).
  std::atomic<std::uint64_t> finals_written_{0};
  std::atomic<std::uint64_t> partials_written_{0};
  // Values at the previous metrics line; touched only by T6.
  SessionTime last_time_{0};
  std::uint64_t last_in_ = 0;
  std::uint64_t last_processed_ = 0;
  LatencyCounts last_vision_{};
  LatencyCounts last_decode_late_{};
  LatencyCounts last_audio_late_{};
};

}  // namespace democue
