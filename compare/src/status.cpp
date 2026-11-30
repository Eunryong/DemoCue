#include <algorithm>
#include <cassert>
#include <cstdint>
#include <optional>
#include <span>

#include "democue/audio_ring.h"
#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/speech.h"
#include "democue/speech_segmenter.h"
#include "intent.h"

namespace democue::compare {
namespace {

// Open speech turns final no sooner than the segmenter's end silence (design.md 5.5). An open
// intent end waits on the agent's next check, polled at the same pace.
constexpr std::int64_t kOpenSpeechRetryMs = sample_to_ms(kEndSilenceSamples);
// Draft: about one poll per stable-to-OCR p50 of 305 ms (docs/decisions/ocr-queue-p2.md).
constexpr std::int64_t kOcrRetryMs = 250;

// The comparison 2 window of a heard span, as sync.cpp reads scenes for its terms (7.4 row none).
// A pending scene outside the snapshot was evicted and is older than any retained unit.
bool ocr_pending_in(const Snapshot& snapshot, std::span<const std::int64_t> pending,
                    const Heard& heard, const Thresholds& thresholds) {
  const std::int64_t t0 = heard.t_start_ms - thresholds.window_ms;
  const std::int64_t t1 = heard.t_end_ms + thresholds.window_ms;
  return std::ranges::any_of(pending, [&](std::int64_t id) {
    const auto scene = std::ranges::find(snapshot.scenes, id, &Scene::scene_id);
    return scene != snapshot.scenes.end() && scene->t_start_ms <= t1 && scene->t_end_ms >= t0;
  });
}

}  // namespace

NarrationIntent closed_at(const TimedIntent& intent, std::int64_t now_ms) {
  return {
      .intent_id = intent.intent_id,
      .text = intent.text,
      .t_start_ms = intent.t_start_ms,
      .t_end_ms = intent.t_end_ms.value_or(std::max(intent.t_start_ms, now_ms)),
  };
}

CheckStatus check_status(const Snapshot& snapshot, const TimedIntent& intent,
                         const NarrationCheck& check, const LiveState& live,
                         const Thresholds& thresholds) {
  assert(check.speech.has_value());  // analyze gives every intent unit comparison 1
  const NarrationIntent window = closed_at(intent, live.now_ms);
  const std::int64_t close_ms = window.t_end_ms + kIntentLateMs;
  const bool open = live.now_ms < close_ms;
  const bool heard_any = std::ranges::any_of(
      snapshot.finals, [&](const Utterance& u) { return in_comparison_window(window, u); });
  if (!open && !heard_any) {
    return {.maturity = Maturity::kNoSpeech, .retry_after_ms = std::nullopt};
  }
  std::optional<std::int64_t> retry;
  const auto wait = [&](std::int64_t ms) { retry = std::min(retry.value_or(ms), ms); };
  if (!intent.t_end_ms || (live.speech_open && open)) {
    wait(kOpenSpeechRetryMs);
  }
  if (check.speech->alignment.missing > 0 && open) {
    wait(close_ms - live.now_ms);
  }
  if (check.heard) {
    // The scene after the heard span is not known until its comparison 2 window has passed.
    const std::int64_t settled_ms = check.heard->t_end_ms + thresholds.window_ms;
    if (live.now_ms < settled_ms) {
      wait(settled_ms - live.now_ms);
    }
    if (ocr_pending_in(snapshot, live.ocr_pending_scenes, *check.heard, thresholds)) {
      wait(kOcrRetryMs);
    }
  }
  return {.maturity = retry ? Maturity::kPending : Maturity::kFinal, .retry_after_ms = retry};
}

}  // namespace democue::compare
