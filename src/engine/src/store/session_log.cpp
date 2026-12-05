#include "democue/session_log.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/ocr_worker.h"
#include "democue/picture.h"
#include "democue/session_clock.h"
#include "democue/shared/log_names.h"
#include "democue/shared/report_names.h"
#include "democue/shared/wire_name.h"
#include "democue/speech.h"
#include "democue/vision.h"

namespace democue {

namespace {

namespace fs = std::filesystem;

std::int64_t to_ms(SessionTime t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(t).count();
}

std::string json(const LatencyStats& s) {
  return std::format(R"({{"p50":{},"p95":{},"max":{},"count":{}}})", s.p50, s.p95, s.max, s.count);
}

std::string_view name(OcrDropReason r) {
  switch (r) {
    case OcrDropReason::kQueueFull:
      return "queue_full";
    case OcrDropReason::kSuperseded:
      return "superseded";
  }
  return "";
}

// The two-character JSON escape of `c`, or empty. Preferred over \uXXXX, which OpenCV's JSON
// reader (used by dev bench) rejects.
std::string_view short_escape(char c) {
  switch (c) {
    case '"':
      return R"(\")";
    case '\\':
      return R"(\\)";
    case '\b':
      return R"(\b)";
    case '\f':
      return R"(\f)";
    case '\n':
      return R"(\n)";
    case '\r':
      return R"(\r)";
    case '\t':
      return R"(\t)";
    default:
      return {};
  }
}

// RFC 8259 string escaping; UTF-8 bytes pass through unchanged.
std::string json_string(std::string_view text) {
  constexpr unsigned char kFirstPrintable = 0x20;
  std::string out = "\"";
  for (const char c : text) {
    if (const std::string_view escape = short_escape(c); !escape.empty()) {
      out += escape;
    } else if (static_cast<unsigned char>(c) < kFirstPrintable) {
      out += std::format("\\u{:04x}", static_cast<unsigned char>(c));
    } else {
      out += c;
    }
  }
  out += '"';
  return out;
}

std::string json(const SceneStart& s) {
  return std::format(R"({{"event":"{}","scene_id":{},"t_ms":{},"transition":"{}",)"
                     R"("transition_score":{{"diff_ratio":{:.4f},"window_diff_ratio":{:.4f}}}}})",
                     wire_name(LogEvent::kSceneStart), s.scene_id, s.t_ms, wire_name(s.transition),
                     s.diff_ratio, s.window_diff_ratio);
}

std::string json(const SceneStable& s) {
  return std::format(
      R"({{"event":"{}","scene_id":{},"t_ms":{},"keyframe":{{"t_ms":{},"sharpness":{:.1f}}}}})",
      wire_name(LogEvent::kSceneStable), s.scene_id, s.t_ms, s.keyframe.t_ms, s.keyframe.sharpness);
}

std::string json(const SceneMotion& m) {
  return std::format(
      R"({{"event":"{}","scene_id":{},"t_start_ms":{},"t_end_ms":{},"peak_ratio":{:.4f},)"
      R"("box":[{},{},{},{}]}})",
      wire_name(LogEvent::kSceneMotion), m.scene_id, m.t_start_ms, m.t_end_ms, m.peak_ratio,
      m.box.x, m.box.y, m.box.width, m.box.height);
}

std::string json(const OcrBlock& b) {
  const auto& [tl, tr, br, bl] = b.box;
  return std::format(R"({{"text":{},"confidence":{:.3f},"box":[[{},{}],[{},{}],[{},{}],[{},{}]]}})",
                     json_string(b.text), b.confidence, tl.x, tl.y, tr.x, tr.y, br.x, br.y, bl.x,
                     bl.y);
}

std::string json(const PictureScores& scores) {
  std::string out;
  for (std::size_t c = 0; c < kPictureClassCount; ++c) {
    const cv::Rect& b = scores.at(c).box;
    out +=
        std::format(R"({}{{"class":"{}","score":{:.4f},"box":[{},{},{},{}]}})", c == 0 ? "" : ",",
                    kPictureClasses.at(c), scores.at(c).score, b.x, b.y, b.width, b.height);
  }
  return out;
}

std::string json(const OcrReady& r) {
  std::string blocks;
  for (const OcrBlock& b : r.blocks) {
    blocks += (blocks.empty() ? "" : ",") + json(b);
  }
  // Left out at speed=max, where the scene start has no session time.
  const std::string latency =
      r.latency_ms ? std::format(R"("ocr_latency_ms":{},)", *r.latency_ms) : "";
  return std::format(R"({{"event":"{}","scene_id":{},"ocr_status":"{}","t_ms":{},)"
                     R"("keyframe_t_ms":{},"image":[{},{}],{}"detect_ms":{},"recognize_ms":{},)"
                     R"("picture_ms":{},"blocks":[{}],"pictures":[{}]}})",
                     wire_name(LogEvent::kSceneOcr), r.scene_id, wire_name(OcrStatus::kReady),
                     r.t_ms, r.keyframe_t_ms, r.image.width, r.image.height, latency, r.detect_ms,
                     r.recognize_ms, r.picture_ms, blocks, json(r.pictures));
}

std::string json(const OcrDropped& d) {
  return std::format(R"({{"event":"{}","scene_id":{},"ocr_status":"{}","reason":"{}"}})",
                     wire_name(LogEvent::kSceneOcr), d.scene_id, wire_name(OcrStatus::kDropped),
                     name(d.reason));
}

std::string json_or_null(const std::optional<std::int64_t>& value) {
  return value ? std::to_string(*value) : "null";
}

std::string json(const Utterance& u) {
  std::string words;
  for (const Word& w : u.words) {
    // [form, tag, begin, end] per morpheme: a final has a few per word, so arrays keep it short.
    std::string morphs;
    for (const Morph& m : w.morphs) {
      morphs += std::format("{}[{},{},{},{}]", morphs.empty() ? "" : ",", json_string(m.form),
                            json_string(m.tag), m.begin, m.end);
    }
    words += std::format(
        R"({}{{"text":{},"t_start_ms":{},"t_end_ms":{},"prob":{:.3f},"morphs":[{}]}})",
        words.empty() ? "" : ",", json_string(w.text), w.t_start_ms, w.t_end_ms, w.prob, morphs);
  }
  const std::optional<std::int64_t> latency =
      u.final ? u.final->asr_latency_ms : std::optional<std::int64_t>();
  const std::optional<std::int64_t> decode =
      u.final ? std::optional(u.final->decode_ms) : std::optional<std::int64_t>();
  return std::format(
      R"({{"event":"{}","utterance_id":{},"status":"{}","t_start_ms":{},"t_end_ms":{},)"
      R"("text":{},"words":[{}],"avg_prob":{:.3f},"degraded":{},"asr_latency_ms":{},)"
      R"("decode_ms":{}}})",
      wire_name(LogEvent::kUtterance), u.utterance_id,
      wire_name(u.final ? UtteranceStatus::kFinal : UtteranceStatus::kPartial), u.t_start_ms,
      u.t_end_ms, json_string(u.text), words, u.avg_prob, u.degraded, json_or_null(latency),
      json_or_null(decode));
}

// Matches are left out: the counts carry them and the diffs are what comparison 1 reports.
std::string json(const compare::IntentAlignment& a) {
  const compare::ScriptAlignment& s = a.alignment;
  std::string ids;
  for (const std::int64_t id : a.utterance_ids) {
    ids += std::format("{}{}", ids.empty() ? "" : ",", id);
  }
  std::string diffs;
  for (const compare::WordDiff& d : s.diffs) {
    if (d.kind != DiffKind::kMatch) {
      diffs +=
          std::format(R"({}{{"kind":"{}","intended":{},"heard":{},"t_ms":{},"similarity":{:.3f}}})",
                      diffs.empty() ? "" : ",", wire_name(d.kind), json_string(d.intended),
                      json_string(d.heard), d.t_ms, d.similarity);
    }
  }
  return std::format(
      R"({{"event":"{}","intent_id":{},"utterance_ids":[{}],"wer":{:.4f},)"
      R"("coverage":{:.4f},"actual_start_ms":{},"actual_end_ms":{},"delay_ms":{},"matched":{},)"
      R"("substituted":{},"missing":{},"inserted":{},"diffs":[{}]}})",
      wire_name(LogEvent::kAlignment), a.intent_id, ids, s.wer, s.coverage,
      json_or_null(s.actual_start_ms), json_or_null(s.actual_end_ms), json_or_null(a.delay_ms),
      s.matched, s.substituted, s.missing, s.inserted, diffs);
}

// One line per registration or update; the report reads the last line per intent_id.
std::string json(const compare::TimedIntent& i) {
  return std::format(
      R"({{"event":"{}","intent_id":{},"text":{},"t_start_ms":{},"t_end_ms":{},"hint":"{}"}})",
      wire_name(LogEvent::kIntent), i.intent_id, json_string(i.text), i.t_start_ms,
      json_or_null(i.t_end_ms), wire_name(i.hint));
}

std::ofstream open_for_writing(const fs::path& file) {
  std::ofstream out(file);
  if (!out) {
    throw std::runtime_error("cannot write " + file.string());
  }
  return out;
}

void check(const std::ofstream& out, const fs::path& file) {
  if (!out) {
    throw std::runtime_error("cannot write " + file.string());
  }
}

}  // namespace

SessionLog::SessionLog(const fs::path& dir, PipelineMetrics& metrics, Backpressure policy)
    : dir_(dir), metrics_(metrics), policy_(policy) {
  std::error_code error;
  fs::create_directories(dir, error);
  if (error) {
    throw std::runtime_error("cannot create " + dir.string() + ": " + error.message());
  }
  metrics_file_ = open_for_writing(dir / "metrics.jsonl");
  scenes_file_ = open_for_writing(dir / "scenes.jsonl");
  utterances_file_ = open_for_writing(dir / "utterances.jsonl");
  alignments_file_ = open_for_writing(dir / "alignments.jsonl");
  intents_file_ = open_for_writing(dir / "intents.jsonl");
  pending_.reserve(kSessionLogCapacity);
  pending_asr_.reserve(kSessionLogCapacity);
  writing_.reserve(2 * kSessionLogCapacity);  // both queues, full
  writing_asr_.reserve(kSessionLogCapacity);
}

// One atomic add and a notify, no lock: T2 may call it (CONTRIBUTING.md 4).
void SessionLog::wake_writer() {
  generation_.fetch_add(1);
  generation_.notify_one();
}

void SessionLog::queue(JournalEvent event, bool may_wait) {
  {
    std::unique_lock lock(pending_mutex_, std::defer_lock);
    if (may_wait) {
      lock.lock();
    } else {
      // T2 waits only offline (CONTRIBUTING.md 4): if the writer holds the lock for its swap, drop
      // and count.
      static_cast<void>(lock.try_lock());
    }
    if (!lock.owns_lock() || pending_.size() == kSessionLogCapacity) {
      metrics_.log_dropped.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    pending_.push_back(std::move(event));
  }
  wake_writer();
}

void SessionLog::record(const SceneEvent& event) {
  queue(std::visit([](const auto& e) -> JournalEvent { return e; }, event),
        policy_ == Backpressure::kBlock);
}

void SessionLog::record(const SceneMotion& motion) {
  queue(motion, policy_ == Backpressure::kBlock);
}

void SessionLog::record(OcrReady result) { queue(std::move(result), true); }

void SessionLog::record(const OcrDropped& drop) { queue(drop, policy_ == Backpressure::kBlock); }

void SessionLog::record(const Utterance& utterance) { queue_asr(utterance); }

void SessionLog::record(const compare::IntentAlignment& alignment) { queue_asr(alignment); }

void SessionLog::record(const SpeechStarted& started) { queue_asr(started); }

void SessionLog::record(const SpeechEnded& ended) { queue_asr(ended); }

bool SessionLog::record(const compare::TimedIntent& intent) { return queue_asr(intent); }

// T5 may wait here: the writer holds the lock only to swap the vectors, and a final or alignment
// is worth the wait (CONTRIBUTING.md 4 forbids waits in T2 and T4 only).
bool SessionLog::queue_asr(JournalEvent record) {
  {
    const std::scoped_lock lock(asr_mutex_);
    // T7 swaps for its last batch under this lock after it has seen closed_, so an event queued
    // while closed_ reads false is still written. Only request threads record after close.
    if (closed_.load()) {
      return false;
    }
    if (pending_asr_.size() == kSessionLogCapacity) {
      metrics_.log_dropped.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    pending_asr_.push_back(std::move(record));
  }
  wake_writer();
  return true;
}

bool SessionLog::wait_events() {
  generation_.wait(seen_);
  // Read before write_events swaps the queues, so an event queued after the swap changes the
  // generation again and the next wait returns at once.
  seen_ = generation_.load();
  return !closed_.load();
}

void SessionLog::close() {
  closed_.store(true);
  wake_writer();
}

void SessionLog::write(const JournalEvent& event) {
  std::visit(
      [&]<class Event>(const Event& e) {
        if constexpr (std::is_same_v<Event, Utterance>) {
          utterances_file_ << json(e) << '\n';
          ++(e.final ? finals_written_ : partials_written_);
        } else if constexpr (std::is_same_v<Event, compare::IntentAlignment>) {
          alignments_file_ << json(e) << '\n';
        } else if constexpr (std::is_same_v<Event, compare::TimedIntent>) {
          intents_file_ << json(e) << '\n';
        } else if constexpr (!std::is_same_v<Event, SpeechStarted> &&
                             !std::is_same_v<Event, SpeechEnded>) {
          scenes_file_ << json(e) << '\n';
        }
      },
      event);
}

std::span<const JournalEvent> SessionLog::write_events() {
  writing_.clear();
  {
    const std::scoped_lock lock(pending_mutex_);
    pending_.swap(writing_);
  }
  {
    const std::scoped_lock lock(asr_mutex_);
    pending_asr_.swap(writing_asr_);
  }
  writing_.insert(writing_.end(), std::make_move_iterator(writing_asr_.begin()),
                  std::make_move_iterator(writing_asr_.end()));
  writing_asr_.clear();
  for (const JournalEvent& event : writing_) {
    write(event);
  }
  for (auto [file, name] : {
           std::pair{&scenes_file_, "scenes.jsonl"},
           std::pair{&utterances_file_, "utterances.jsonl"},
           std::pair{&alignments_file_, "alignments.jsonl"},
           std::pair{&intents_file_, "intents.jsonl"},
       }) {
    file->flush();
    check(*file, dir_ / name);
  }
  return writing_;
}

void SessionLog::write_metrics(SessionTime now, std::size_t frame_queue_depth,
                               std::size_t ocr_queue_depth) {
  const double seconds = std::chrono::duration<double>(now - last_time_).count();
  const std::uint64_t in = metrics_.frames_in.load(std::memory_order_relaxed);
  const std::uint64_t processed = metrics_.frames_processed.load(std::memory_order_relaxed);
  const LatencyCounts vision = metrics_.vision.counts();
  const LatencyCounts decode_late = metrics_.decode_late.counts();
  const LatencyCounts audio_late = metrics_.audio_late.counts();
  const auto fps = [&](std::uint64_t now_count, std::uint64_t last) {
    return seconds > 0 ? static_cast<double>(now_count - last) / seconds : 0;
  };
  metrics_file_ << std::format(
      R"({{"t_ms":{},"fps":{{"in":{:.2f},"vision":{:.2f}}},"queue":{{"frame":{},"ocr":{}}},)"
      R"("latency":{{"vision":{},"decode_late":{},"audio_late":{}}},)"
      R"("dropped":{{"frames_queue_full":{},"log":{},"ocr_queue_full":{},"ocr_superseded":{},)"
      R"("audio_samples":{},"asr_partial_skipped":{},"asr_audio_skipped_ms":{}}}}})"
      "\n",
      to_ms(now), fps(in, last_in_), fps(processed, last_processed_), frame_queue_depth,
      ocr_queue_depth, json(latency_stats(vision, last_vision_)),
      json(latency_stats(decode_late, last_decode_late_)),
      json(latency_stats(audio_late, last_audio_late_)),
      metrics_.frames_dropped_queue_full.load(std::memory_order_relaxed),
      metrics_.log_dropped.load(std::memory_order_relaxed),
      metrics_.ocr_dropped_queue_full.load(std::memory_order_relaxed),
      metrics_.ocr_dropped_superseded.load(std::memory_order_relaxed),
      metrics_.audio_dropped_samples.load(std::memory_order_relaxed),
      metrics_.asr_partial_skipped.load(std::memory_order_relaxed),
      metrics_.asr_audio_skipped_ms.load(std::memory_order_relaxed));
  metrics_file_.flush();
  check(metrics_file_, dir_ / "metrics.jsonl");
  last_time_ = now;
  last_in_ = in;
  last_processed_ = processed;
  last_vision_ = vision;
  last_decode_late_ = decode_late;
  last_audio_late_ = audio_late;
}

SessionSummary SessionLog::summary(SessionTime now) const {
  return {
      .duration_ms = to_ms(now),
      .media_end_ms = std::max(metrics_.last_frame_ms.load(), metrics_.audio_end_ms.load()),
      .speed = std::nullopt,  // the engine knows it
      .counts =
          {
              .frames_in = metrics_.frames_in.load(),
              .frames_processed = metrics_.frames_processed.load(),
              .frames_dropped = metrics_.frames_dropped_queue_full.load(),
              .log_dropped = metrics_.log_dropped.load(),
              .ocr_dropped_queue_full = metrics_.ocr_dropped_queue_full.load(),
              .ocr_dropped_superseded = metrics_.ocr_dropped_superseded.load(),
              .audio_dropped_samples = metrics_.audio_dropped_samples.load(),
              .utterances_final = finals_written_.load(),
              .utterances_partial = partials_written_.load(),
              .asr_partial_skipped = metrics_.asr_partial_skipped.load(),
              .asr_audio_skipped_ms = metrics_.asr_audio_skipped_ms.load(),
          },
      .latency_ms =
          {
              .vision = latency_stats(metrics_.vision.counts(), LatencyCounts{}),
              .decode_late = latency_stats(metrics_.decode_late.counts(), LatencyCounts{}),
              .audio_late = latency_stats(metrics_.audio_late.counts(), LatencyCounts{}),
          },
      .report_ready = true,
  };
}

void SessionLog::write_summary(const SessionSummary& summary) const {
  assert(summary.report_ready);
  const fs::path file = dir_ / "summary.json";
  std::ofstream out = open_for_writing(file);
  const SessionSummary::Counts& c = summary.counts;
  out << std::format(R"({{"duration_ms":{},"media_end_ms":{},"speed":{},)"
                     R"("counts":{{"frames_in":{},"frames_processed":{},"frames_dropped":{},)"
                     R"("log_dropped":{},"ocr_dropped_queue_full":{},"ocr_dropped_superseded":{},)"
                     R"("audio_dropped_samples":{},"utterances_final":{},"utterances_partial":{},)"
                     R"("asr_partial_skipped":{},"asr_audio_skipped_ms":{}}},)"
                     R"("latency_ms":{{"vision":{},"decode_late":{},"audio_late":{}}}}})"
                     "\n",
                     summary.duration_ms, summary.media_end_ms,
                     summary.speed ? std::format("{}", *summary.speed) : "null", c.frames_in,
                     c.frames_processed, c.frames_dropped, c.log_dropped, c.ocr_dropped_queue_full,
                     c.ocr_dropped_superseded, c.audio_dropped_samples, c.utterances_final,
                     c.utterances_partial, c.asr_partial_skipped, c.asr_audio_skipped_ms,
                     json(summary.latency_ms.vision), json(summary.latency_ms.decode_late),
                     json(summary.latency_ms.audio_late));
  check(out, file);
}

}  // namespace democue
