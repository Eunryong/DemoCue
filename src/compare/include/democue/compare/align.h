#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "democue/speech.h"

namespace democue::compare {

struct AlignThresholds {
  double word_match_sim;  // a script word matches when its jamo similarity reaches this (T_word)
};

// T_word 0.8 is the design.md 7.2 draft value; 1.0 counts every ASR slip, for WER.
inline constexpr AlignThresholds kComparisonThresholds{.word_match_sim = 0.8};
inline constexpr AlignThresholds kStrictThresholds{.word_match_sim = 1.0};

enum class DiffKind : std::uint8_t { kMatch, kSubstituted, kMissing, kInserted };

// The name of a diff kind in alignments.jsonl and report.json.
std::string_view wire_name(DiffKind kind);

// One row of comparison 1 (design.md 7.2 step 3). intended is empty for kInserted, heard is empty
// for kMissing; both are surface text as written in the script and by whisper.
struct WordDiff {
  DiffKind kind = DiffKind::kMatch;
  std::string intended;
  std::string heard;
  // First heard word's start; for kMissing, the end of the heard word before the gap.
  std::int64_t t_ms = 0;
  float similarity = 0;  // jamo similarity (design.md 7.1); 0 for kMissing and kInserted
};

struct ScriptAlignment {
  std::vector<WordDiff> diffs;  // every script word in order, kInserted rows where they occur
  int matched = 0;
  int substituted = 0;
  int missing = 0;
  int inserted = 0;
  double wer = 0;                               // (S + D + I) / script words
  double coverage = 0;                          // matched / script words
  std::optional<std::int64_t> actual_start_ms;  // first aligned heard word
  std::optional<std::int64_t> actual_end_ms;    // last aligned heard word
};

// Aligns the whole script against the words of finals (time order), skipping heard words before
// and after it for free, and reports per-word differences (design.md 5.6, 7.2, D-6 option A).
ScriptAlignment align_script(std::string_view script_text, std::span<const Utterance> finals,
                             const AlignThresholds& thresholds);

// Comparison 1 of one intent against the finals in its window (design.md 7.2).
struct IntentAlignment {
  std::int64_t intent_id = 0;
  std::vector<std::int64_t> utterance_ids;  // the finals in the window, in time order
  ScriptAlignment alignment;
  std::optional<std::int64_t> delay_ms;  // actual_start_ms - intent t_start_ms
};

// 2 s before and T_late = 5 s after the intent (design.md 7.2 drafts): a TTS start can lag by
// seconds, and half of the largest eval shift (10 s) still counts as the same sentence.
inline constexpr std::int64_t kIntentLeadMs = 2000;
inline constexpr std::int64_t kIntentLateMs = 5000;

// True if `final` overlaps the intent or starts within [s - kIntentLeadMs, e + kIntentLateMs]
// (design.md 7.2).
bool in_comparison_window(const NarrationIntent& intent, const Utterance& final);

// Aligns the intent text against those of `finals` (time order) that are in its window, at the
// comparison threshold T_word.
IntentAlignment align_intent(const NarrationIntent& intent, std::span<const Utterance> finals);

}  // namespace democue::compare
