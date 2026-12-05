#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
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

// The axis-aligned box around an OCR quad, corners as [x, y] in any order, widened to whole pixels.
inline Box bounding_box(const std::array<std::array<float, 2>, 4>& quad) {
  float min_x = std::numeric_limits<float>::max();
  float min_y = min_x;
  float max_x = std::numeric_limits<float>::lowest();
  float max_y = max_x;
  for (const auto& [x, y] : quad) {
    min_x = std::min(min_x, x);
    min_y = std::min(min_y, y);
    max_x = std::max(max_x, x);
    max_y = std::max(max_y, y);
  }
  const auto x = static_cast<int>(std::floor(min_x));
  const auto y = static_cast<int>(std::floor(min_y));
  return {
      .x = x,
      .y = y,
      .w = static_cast<int>(std::ceil(max_x)) - x,
      .h = static_cast<int>(std::ceil(max_y)) - y,
  };
}

// One OCR block as recognized. Its role (UI text or subtitle) is decided in compare.
struct ScreenBlock {
  std::string text;  // UTF-8 as OCR read it
  float confidence = 0;
  Box box;
};

// How much the keyframe shows one picture class (docs/decisions/picture-encoder.md).
struct PictureScore {
  std::string cls;  // a name in the engine's kPictureClasses
  float score = 0;  // the best patch's similarity to the class prompts
  Box box;          // that patch
};

// The OCR of a stable scene's keyframe.
struct OcrResult {
  int image_w = 0;  // keyframe size the boxes refer to; the subtitle rule needs it
  int image_h = 0;
  std::vector<ScreenBlock> blocks;     // detection order; the index is the block id (6.2)
  std::vector<PictureScore> pictures;  // empty in logs written before picture scoring
};

enum class NoOcr : std::uint8_t {
  kUnstable,  // the scene never became stable (design.md 9.3 short scene)
  kDropped,   // real-time backpressure: a gap, not an empty screen
};

// A contiguous span of visual motion inside the non-subtitle content area of a scene.
struct VisualMotion {
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
  float peak_ratio = 0;
  Box box;
};

struct Scene {
  std::int64_t scene_id = 0;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;  // the next scene's start, or the media end
  std::variant<NoOcr, OcrResult> ocr;
  std::vector<VisualMotion> motions;
};

// What compare reads of a finished session (design.md 5.12 "engine snapshot"), in media time.
struct Snapshot {
  std::vector<Scene> scenes;      // time order, each ending where the next starts
  std::vector<Utterance> finals;  // time order
};

}  // namespace democue::compare
