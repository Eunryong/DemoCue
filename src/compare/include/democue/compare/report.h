#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "democue/compare/align.h"
#include "democue/compare/snapshot.h"
#include "democue/shared/report_names.h"

namespace democue::compare {

// Every threshold of stage 5 in one place. Values are drafts until the first measurement, tuned on
// car and checked on work and food (D-8); `dev report --thresholds` overrides fields for tuning.
struct Thresholds {
  double term_match;       // T_term (7.6): w_conf x jamo similarity at which a term is on screen
  double sync;             // T_sync (7.6): comparison 2 passes at this score
  double coverage;         // T_cov (7.6): comparison 1 passes at this coverage and no substitution
  double heard_line;       // a script line under this coverage was not spoken
  double ocr_confidence;   // T_conf in w_conf(b) = min(1, conf / T_conf) (5.4, 7.6)
  std::int64_t window_ms;  // 7.4 row `none`: pre = post
  std::int64_t dtw_report_ms;  // T_shift (7.7): offsets at least this large are reported
  double dtw_lambda_per_s;     // lambda (7.7): cost per second between unit and scene centres
  bool count_mismatch;         // report the summary count vs list items rule (7.8)
};

inline constexpr Thresholds kThresholds{
    .term_match = 0.8,      // T_word (7.2 draft); a term is a word
    .sync = 0.65,           // D-8: Youden J on the car tune set, docs/decisions/compare-stage5.md
    .coverage = 1.0,        // draft: any missing word fails (7.6 "coverage < T_cov")
    .heard_line = 0.5,      // draft
    .ocr_confidence = 0.5,  // T_conf draft (5.4)
    .window_ms = 1000,      // 7.4 draft
    .dtw_report_ms = 3000,  // 7.7 draft
    .dtw_lambda_per_s = 0.05,  // draft: 20 s apart costs as much as no match
    // Off: precision 0.05 on the eval screens, it cannot tell a total ("멤버 12명") from a list
    // (owner decision, docs/decisions/compare-stage5.md). On again after D-10 B/C or new screens.
    .count_mismatch = false,
};

// design.md 7.6 shift probe offsets (draft, matching the E1 shifts).
inline constexpr std::array<std::int64_t, 10> kShiftProbeMs{
    -10000, -5000, -3000, -2000, -1000, 1000, 2000, 3000, 5000, 10000,
};

// The agent's check (design.md 6.5, 8.5) as a narration unit, in media time.
struct TimedIntent {
  std::int64_t intent_id = 0;
  std::string text;
  std::int64_t t_start_ms = 0;
  std::optional<std::int64_t> t_end_ms;  // absent: still speaking (8.5 without --end)
  Hint hint = Hint::kAuto;
};

// What the narration units are: heard sentences when there is no script, script lines without
// times (D-27 A, comparison 1 against the whole session), or the agent's timed intents
// (comparison 1 in each intent's 7.2 window).
struct HeardSentences {};
struct ScriptLines {
  std::span<const std::string> lines;
};
struct TimedIntents {
  std::vector<TimedIntent> intents;
  std::int64_t now_ms = 0;  // an open end is taken as now
};
using Units = std::variant<HeardSentences, ScriptLines, TimedIntents>;

struct ScriptLine {
  std::size_t index = 0;  // 0-based
};

// design.md 7.2 step 5: the intent's aligned span overlaps another intent's aligned span.
struct Overlap {
  std::int64_t with_utterance_id = 0;  // the final holding the shared stretch (6.6, 8.5)
  std::int64_t overlap_ms = 0;
};

// The timing half of 6.6 SpeechFidelity, which only timed intents have.
struct IntentTiming {
  std::int64_t intent_id = 0;
  std::optional<std::int64_t> delay_ms;  // actual start - intent start; absent when unheard
  std::optional<Overlap> overlap;
};

// Comparison 1 of one script line or timed intent (design.md 6.6 SpeechFidelity).
struct SpeechCheck {
  std::variant<ScriptLine, IntentTiming> unit;
  std::string intended;
  ScriptAlignment alignment;  // all `missing` when the unit was not heard
  // coverage >= T_cov and no substituted word. No |delay_ms| <= T_delay: D-8 has not set T_delay.
  bool ok = false;
};

struct MatchedBlock {
  std::int64_t scene_id = 0;
  std::size_t block = 0;  // index in that scene's OcrResult::blocks
  std::string ocr_text;
  double similarity = 0;  // w_conf x jamo similarity
};

// A term naming a picture class (지도, 차트) that a scene in its window shows.
struct MatchedPicture {
  std::int64_t scene_id = 0;
  PictureScore picture;
};

struct TermEvidence {
  std::string term;                       // normalized content term
  std::int64_t t_ms = 0;                  // when it was heard
  std::optional<MatchedBlock> match;      // best block in the term's window at or above T_term
  std::optional<MatchedPicture> picture;  // set instead of match when a picture matched
};

struct ShiftProbe {
  std::int64_t best_shift_ms = 0;
  double score_at_best = 0;
};

// Comparison 2 of a comparable unit (design.md 6.6 ContentSync).
struct SyncScore {
  double score = 0;
  bool ok = false;  // score >= T_sync
  // Scene the screen evidence comes from: the one holding the most matched weight, or the scene
  // at the heard start when nothing matched. None when nothing matched and no scene was playing.
  std::optional<std::int64_t> scene_id;
  std::vector<TermEvidence> terms;  // every content term, in heard order
  std::optional<ShiftProbe> shift;  // only when !ok
  bool off_screen = false;  // no read screen of the session shows any term the window missed
};

enum class NotComparable : std::uint8_t {
  kIntroHint,       // 7.5 #1: the agent's hint is none
  kNoContentTerms,  // 7.5 #2
  kNoScreenText,    // 7.5 #3: every scene in the window was OCRed and shows no UI text
  // A scene in the window was never OCRed (dropped or unstable) and the read ones show no UI text
  // or fail T_sync (UnreadShortfall): cannot check (7.6).
  kNoOcr,
};

// Comparison 2 fell short of T_sync while a scene in the window was never OCRed: not comparable
// (no_ocr, cause unknown), and the score on the read scenes stays as the evidence. No shift probe.
struct UnreadShortfall {
  SyncScore read;
};

using ContentSync = std::variant<NotComparable, SyncScore, UnreadShortfall>;

// The scored evidence of a unit, comparable or not; null when comparison 2 never ran.
inline const SyncScore* scored(const ContentSync& screen) {
  if (const auto* unread = std::get_if<UnreadShortfall>(&screen)) {
    return &unread->read;
  }
  return std::get_if<SyncScore>(&screen);
}

struct Heard {
  std::string text;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
};

// One narration unit's verdict (design.md 6.6).
struct NarrationCheck {
  // Heard start; for an unheard script line the previous unit's end, for an unheard intent its
  // start.
  std::int64_t t_ms = 0;
  std::optional<SpeechCheck> speech;  // absent iff the unit is a heard sentence
  std::optional<Heard> heard;         // absent iff the line was not heard
  ContentSync screen;
  std::optional<std::int64_t> dtw_offset_ms;  // only when |offset| >= T_shift (7.7)
  Cause cause = Cause::kNone;
};

struct Evidence {
  std::size_t block = 0;  // index in the scene's OcrResult::blocks
  std::string text;
};

struct CountMismatch {
  std::string label;
  int summary_count = 0;
  int list_items = 0;
  bool list_truncated = false;  // 7.8 step 3; confidence is halved
};

// first is the upper of the two places. Values are not integers: "남은 거리 8.7 km" vs "7.8 km".
struct ValueMismatch {
  std::string label;
  std::string unit;  // normalized counter or measure ("킬로미터", "건")
  double first = 0;
  double second = 0;
};

struct ExclusiveStates {
  std::string first;
  std::string second;
};

// design.md 6.7. The rule is the finding kind (D-10 A: generic rules only).
struct ConsistencyFinding {
  std::int64_t scene_id = 0;
  std::variant<CountMismatch, ExclusiveStates, ValueMismatch> what;
  std::vector<Evidence> evidence;
  double confidence = 0;  // min OCR confidence of the evidence (x 0.5 when truncated)
};

// design.md 6.8, problems only: a unit with cause != none gives one item whose type follows the
// cause (tts: speech_fidelity, else content_sync); a finding gives one internal_consistency item.
// analyze() gives no kPipelineGap: the report adds one per scene whose OCR the snapshot shows
// dropped.
struct ReportItem {
  std::int64_t t_ms = 0;
  ItemType type = ItemType::kContentSync;
  Cause cause = Cause::kNone;  // findings: kContent, an app-state problem (7.6 table)
  double severity = 0;         // 6.8 "점수 미달 폭"
  // Into checks, findings for kInternalConsistency, or the snapshot's scenes for kPipelineGap.
  std::size_t index = 0;
};

struct Report {
  std::vector<NarrationCheck> checks;        // time order; every unit, ok ones included
  std::vector<ConsistencyFinding> findings;  // scene order
  std::vector<ReportItem> items;             // time order
};

// The verdicts over a snapshot: comparison 1 per script line or intent, comparison 2 and the
// cause per narration unit, unit-to-scene alignment, and the consistency findings of every OCRed
// scene.
Report analyze(const Snapshot& snapshot, const Units& narration, const Thresholds& thresholds);

// Whether an intent's verdict can still change (design.md 6.6 status, 7.2 step 6).
enum class Maturity : std::uint8_t { kFinal, kPending, kNoSpeech };

struct CheckStatus {
  Maturity maturity = Maturity::kPending;
  std::optional<std::int64_t> retry_after_ms;  // only when pending: when a reason can change
};

// What the engine knows at now_ms beyond the snapshot.
struct LiveState {
  std::int64_t now_ms = 0;
  bool speech_open = false;  // VAD speaking, or a partial without its final
  // Scenes whose OCR can still arrive: OCR in flight, or the current scene before it is stable.
  // The snapshot holds them as NoOcr::kUnstable.
  std::span<const std::int64_t> ocr_pending_scenes;
};

// The status of `check`, analyze's verdict for `intent` over `snapshot`.
CheckStatus check_status(const Snapshot& snapshot, const TimedIntent& intent,
                         const NarrationCheck& check, const LiveState& live,
                         const Thresholds& thresholds);

}  // namespace democue::compare
