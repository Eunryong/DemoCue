#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "democue/asr.h"
#include "democue/audio_ring.h"
#include "democue/compare/align.h"
#include "democue/metrics.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/speech_segmenter.h"

namespace democue {

namespace {

// Unprocessed audio beyond 80% of the ring (24 s) is skipped (design.md 9.3).
constexpr std::int64_t kBacklogSkipSamples = static_cast<std::int64_t>(kAudioRingSamples) * 4 / 5;
constexpr std::chrono::milliseconds kPollInterval{10};  // one VAD frame
constexpr double kMicrosPerSample = 1e6 / kSampleRate;

std::int64_t to_ms(SessionTime t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(t).count();
}

void fill_text(Utterance& u) {
  float prob_sum = 0;
  for (const Word& w : u.words) {
    u.text += (u.text.empty() ? "" : " ") + w.text;
    prob_sum += w.prob;
  }
  u.avg_prob = u.words.empty() ? 0 : prob_sum / static_cast<float>(u.words.size());
}

}  // namespace

AsrWorker::AsrWorker(AudioRing& ring, SessionLog& log, PipelineMetrics& metrics,
                     Transcribe transcribe, AsrOptions options)
    : ring_(ring),
      log_(log),
      metrics_(metrics),
      transcribe_(std::move(transcribe)),
      speed_(options.speed),
      intents_(std::move(options.intents)),
      tag_morphs_(std::move(options.tag_morphs)) {
  decode_buffer_.reserve(kAudioRingSamples);
}

bool AsrWorker::drain(const SessionClock& clock) {
  for (;;) {
    const bool closed = ring_.closed();  // before written(), so written() is final when closed
    const std::int64_t written = ring_.written();
    if (speed_ && written - position_ > kBacklogSkipSamples) {
      skip_backlog(written);
    }
    if (written - position_ < kVadFrameSamples) {
      if (closed) {
        const auto final = segmenter_.finish(position_);
        announce_speech(final);
        if (final) {
          decode(*final, clock);
        }
      }
      return !closed;
    }
    ring_.read(position_, frame_);
    const auto request = segmenter_.push(position_, frame_dbfs(frame_));
    position_ += kVadFrameSamples;
    announce_speech(request);
    if (request) {
      handle(*request, clock);
    }
    ring_.release(segmenter_.retain_from());
  }
}

void AsrWorker::run(SessionClock& clock) {
  while (drain(clock)) {
    clock.sleep_until(clock.now() + kPollInterval);
  }
}

// Logs the edges the segmenter's last step crossed: the end of speech before its final is decoded,
// and the start of each new utterance in speech, including the next one after a forced cut.
void AsrWorker::announce_speech(const std::optional<DecodeRequest>& request) {
  const std::optional<OpenSpeech> open = segmenter_.speech();
  if (announced_ && !open) {
    const bool final = request && request->kind == DecodeKind::kFinal;
    log_.record(SpeechEnded{
        .utterance_id = *announced_,
        .t_ms = sample_to_ms(final ? request->speech_end_sample : position_),
    });
  }
  if (open && open->utterance_id != announced_) {
    log_.record(SpeechStarted{
        .utterance_id = open->utterance_id,
        .t_ms = sample_to_ms(open->onset_sample),
    });
  }
  announced_ = open ? std::optional(open->utterance_id) : std::nullopt;
}

void AsrWorker::handle(const DecodeRequest& request, const SessionClock& clock) {
  if (request.kind == DecodeKind::kPartial) {
    if (!speed_) {
      return;  // nobody reads partials during an offline run (design.md 9.7)
    }
    // More than a step behind the live edge: skip the partial, never the final (design.md 9.3).
    if (ring_.written() - request.end_sample > kPartialStepSamples) {
      metrics_.asr_partial_skipped.fetch_add(1, std::memory_order_relaxed);
      return;
    }
  }
  decode(request, clock);
}

void AsrWorker::decode(const DecodeRequest& request, const SessionClock& clock) {
  decode_buffer_.resize(static_cast<std::size_t>(request.end_sample - request.begin_sample));
  ring_.read(request.begin_sample, decode_buffer_);
  const SessionTime started = clock.now();
  Utterance u{
      .utterance_id = request.utterance_id,
      .t_start_ms = sample_to_ms(request.speech_begin_sample),
      .t_end_ms = sample_to_ms(request.speech_end_sample),
      .text = {},
      .words = transcribe_(decode_buffer_, sample_to_ms(request.begin_sample)),
      .avg_prob = 0,
      .degraded = degraded_,
      .final = std::nullopt,
  };
  fill_text(u);
  if (request.kind == DecodeKind::kPartial) {
    log_.record(u);
    return;
  }
  u.final = FinalInfo{.asr_latency_ms = std::nullopt, .decode_ms = to_ms(clock.now() - started)};
  if (tag_morphs_) {
    (*tag_morphs_)(u.words);
  }
  degraded_ = false;
  if (!intents_.empty()) {
    finals_.push_back(u);
  }
  std::vector<compare::IntentAlignment> alignments;
  for (const NarrationIntent& intent : intents_) {
    if (compare::in_comparison_window(intent, u)) {
      alignments.push_back(compare::align_intent(intent, finals_));
    }
  }
  // The latency ends once comparison 1 is ready (design.md 9.4 P3), so alignment is inside it.
  u.final->asr_latency_ms = latency_ms(request.speech_end_sample, clock.now());
  log_.record(u);
  for (const compare::IntentAlignment& a : alignments) {
    log_.record(a);
  }
}

void AsrWorker::skip_backlog(std::int64_t live_edge) {
  metrics_.asr_audio_skipped_ms.fetch_add(
      static_cast<std::uint64_t>(sample_to_ms(live_edge - position_)), std::memory_order_relaxed);
  position_ = live_edge;
  segmenter_.reset(live_edge);
  announce_speech(std::nullopt);
  ring_.release(live_edge);
  degraded_ = true;
}

// Session time when the final is ready minus the time its speech end was played.
std::optional<std::int64_t> AsrWorker::latency_ms(std::int64_t speech_end_sample,
                                                  SessionTime now) const {
  if (!speed_) {
    return std::nullopt;
  }
  const SessionTime played(
      std::llround(static_cast<double>(speech_end_sample) * kMicrosPerSample / *speed_));
  return to_ms(now - played);
}

}  // namespace democue
