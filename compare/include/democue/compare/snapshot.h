#pragma once

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "democue/speech.h"

namespace democue::compare {

// Axis-aligned box in keyframe pixels (design.md 6.2 bbox).
struct Box {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

// One OCR block as recognized. Its role (UI text or subtitle) is decided in compare.
struct ScreenBlock {
  std::string text;  // UTF-8 as OCR read it
  float confidence = 0;
  Box box;
};

// The OCR of a stable scene's keyframe.
struct OcrResult {
  int image_w = 0;  // keyframe size the boxes refer to; the subtitle rule needs it
  int image_h = 0;
  std::vector<ScreenBlock> blocks;  // detection order; the index is the block id (6.2)
};

enum class NoOcr : std::uint8_t {
  kUnstable,  // the scene never became stable (design.md 9.3 short scene)
  kDropped,   // real-time backpressure: a gap, not an empty screen
};

struct Scene {
  std::int64_t scene_id = 0;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;  // the next scene's start, or the media end
  std::variant<NoOcr, OcrResult> ocr;
};

// What compare reads of a finished session (design.md 5.12 "engine snapshot"), in media time.
struct Snapshot {
  std::vector<Scene> scenes;      // time order, each ending where the next starts
  std::vector<Utterance> finals;  // time order
};

}  // namespace democue::compare
