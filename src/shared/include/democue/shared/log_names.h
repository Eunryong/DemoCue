#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "democue/shared/wire_name.h"

// Values of the session log files (design.md 9.5) and of the replies that show the same state. The
// engine writes them; the report, the daemon and dev bench read them back.
namespace democue {

// The "event" of a line in scenes.jsonl, utterances.jsonl, alignments.jsonl or intents.jsonl.
enum class LogEvent : std::uint8_t {
  kSceneStart,
  kSceneStable,
  kSceneOcr,
  kSceneMotion,
  kUtterance,
  kAlignment,
  kIntent,
};
template <>
struct WireNames<LogEvent> {
  static constexpr std::array<std::string_view, 7> kNames{
      "scene_start", "scene_stable", "scene_ocr", "scene_motion",
      "utterance",   "alignment",    "intent",
  };
};

// design.md 6.1 and 8.4 ocr_status. The log has only ready and dropped; observe adds a scene whose
// OCR has not run yet (none) or is running (pending).
enum class OcrStatus : std::uint8_t { kReady, kDropped, kPending, kNone };
template <>
struct WireNames<OcrStatus> {
  static constexpr std::array<std::string_view, 4> kNames{"ready", "dropped", "pending", "none"};
};

// An utterance's status (design.md 6.4).
enum class UtteranceStatus : std::uint8_t { kPartial, kFinal };
template <>
struct WireNames<UtteranceStatus> {
  static constexpr std::array<std::string_view, 2> kNames{"partial", "final"};
};

// How a scene began (design.md 6.1 transition).
enum class Transition : std::uint8_t { kStart, kCut, kGradual };
template <>
struct WireNames<Transition> {
  static constexpr std::array<std::string_view, 3> kNames{"start", "cut", "gradual"};
};

}  // namespace democue
