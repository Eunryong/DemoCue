#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "democue/shared/wire_name.h"

// Values of the comparison results that the check and report replies, report.json, the CLI flags
// and the dev scoring all spell.
namespace democue {

// design.md 6.6 cause. kOffScreen: the words that failed to match are on no screen of the session,
// so the sentence most likely explains rather than reads the screen (design.md 7.6).
enum class Cause : std::uint8_t { kNone, kTts, kScreenTiming, kContent, kUnknown, kOffScreen };
template <>
struct WireNames<Cause> {
  static constexpr std::array<std::string_view, 6> kNames{
      "none", "tts", "screen_timing", "content", "unknown", "off_screen",
  };
};

// design.md 6.5 comparable_hint (D-16 C), the --hint of check (8.5). kScreen is scored like kAuto
// until a rule needs it.
enum class Hint : std::uint8_t { kAuto, kScreen, kNone };
template <>
struct WireNames<Hint> {
  static constexpr std::array<std::string_view, 3> kNames{"auto", "screen", "none"};
};

// design.md 6.8 order, the --types of report and analyze (8.8).
enum class ItemType : std::uint8_t {
  kSpeechFidelity,
  kContentSync,
  kInternalConsistency,
  kPipelineGap,
};
template <>
struct WireNames<ItemType> {
  static constexpr std::array<std::string_view, 4> kNames{
      "speech_fidelity",
      "content_sync",
      "internal_consistency",
      "pipeline_gap",
  };
};

// A comparison 1 word diff (design.md 7.2 step 3), as alignments.jsonl, report.json and the eval
// labels write it.
enum class DiffKind : std::uint8_t { kMatch, kSubstituted, kMissing, kInserted };
template <>
struct WireNames<DiffKind> {
  static constexpr std::array<std::string_view, 4> kNames{
      "match",
      "substituted",
      "missing",
      "inserted",
  };
};

}  // namespace democue
