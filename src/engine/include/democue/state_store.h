#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/snapshot.h"
#include "democue/metrics.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/vision.h"

namespace democue {

// Memory keeps the last 600 s of media time; older ranges are on disk only (D-9).
inline constexpr std::chrono::milliseconds kRetention{600'000};

// A scene's OCR before it is ready (design.md 8.4 ocr_status); a ready scene holds its
// compare::OcrResult instead.
enum class OcrPhase : std::uint8_t {
  kNone,     // not stable yet, or never was
  kPending,  // stable, OCR requested
  kDropped,  // the request was dropped (design.md 9.3)
};

struct LiveScene {
  std::int64_t scene_id = 0;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;  // the next scene's start; the current scene ends at media_now_ms
  std::optional<SceneStable> stable;
  std::variant<OcrPhase, compare::OcrResult> ocr = OcrPhase::kNone;
  float motion_level = 0;  // T2's gauge, last sampled while the scene was current
  std::vector<compare::VisualMotion> motions;
};

struct SpeechState {
  bool speaking = false;  // between SpeechStarted and SpeechEnded
  std::int64_t last_started_id = -1;
  std::int64_t last_final_id = -1;
  std::optional<Utterance> partial;  // the latest partial of the utterance being decoded
};

// Whole-session counts, kept when retention trims the deques (design.md 8.3 stop counts).
struct StoreTotals {
  std::uint64_t scenes = 0;
  std::uint64_t ocr_ready = 0;
  std::uint64_t ocr_dropped = 0;
  std::uint64_t finals = 0;
};

// The recent session state every query reads (design.md 5.7).
struct StoreState {
  std::deque<LiveScene> scenes;  // time order; back() is the current scene
  std::deque<Utterance> finals;  // time order
  SpeechState speech;
  StoreTotals totals;
  std::int64_t media_now_ms = 0;      // the latest frame or audio time when T7 last applied
  std::int64_t retained_from_ms = 0;  // earlier ranges are on disk only
  std::uint64_t version = 0;          // +1 per apply and on close: the event sequence (5.8)
  std::optional<std::string> engine_error;
  bool closed = false;
};

// The StateStore (design.md 5.7) and its change signal (5.8, 4.5: condition variable and sequence
// number). T7 applies the events, the engine closes it at the end or on a worker error, and request
// threads read and wait.
class StateStore {
 public:
  // `retention` other than kRetention is for tests.
  explicit StateStore(std::chrono::milliseconds retention = kRetention);

  // T7. Applies a journal batch in order, samples T2's motion gauge into the current scene, trims
  // what ended before media_now_ms - retention, bumps the version and wakes every waiter.
  void apply(std::span<const JournalEvent> batch, std::int64_t media_now_ms, float motion_level);

  // Marks the session over and wakes every waiter. The first error given is kept.
  void close(std::optional<std::string> engine_error);

  // Runs f(const StoreState&) under the shared lock and returns its result; f should only copy.
  template <class F>
  auto read(F&& f) const -> std::invoke_result_t<F, const StoreState&> {
    const std::shared_lock lock(mutex_);
    return std::forward<F>(f)(state_);
  }

  // Returns once the version differs from `seen`, the store is closed, or `deadline` passes.
  void wait_change(std::uint64_t seen, std::chrono::steady_clock::time_point deadline) const;

  // Threads inside wait_change now.
  [[nodiscard]] std::size_t waiters() const;

 private:
  // Guards state_: T7 writes, request threads read (design.md 4.5).
  mutable std::shared_mutex mutex_;
  mutable std::condition_variable_any changed_;
  StoreState state_;
  // Counts threads in wait_change, for tests that must know a waiter is parked.
  mutable std::atomic<std::size_t> waiters_{0};
  std::chrono::milliseconds retention_;
};

// What compare reads of a live session (design.md 5.12).
struct LiveSnapshot {
  compare::Snapshot snapshot;
  // Scenes whose OCR can still arrive: OCR pending, or the current scene before it is stable.
  std::vector<std::int64_t> ocr_pending_scenes;
};

// The retained scenes and finals as compare sees them. Scenes without OCR yet become
// NoOcr::kUnstable and the current scene ends at media_now_ms.
LiveSnapshot live_snapshot(const StoreState& state);

// T7 (design.md 4.1): each time events are queued, writes them to their files and then applies
// the same batch to `store`, so the disk log and the store cannot diverge. Returns once `log` is
// closed and its last batch applied.
void run_journal(SessionLog& log, StateStore& store, const PipelineMetrics& metrics);

}  // namespace democue
