#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "democue/compare/snapshot.h"

namespace democue::compare {

struct TextBlock {
  std::size_t index = 0;  // in OcrResult::blocks
  std::string text;       // as OCR read it
  std::u32string norm;    // normalize() of the text: no spaces, numbers unified (7.1)
  float confidence = 0;
  Box box;
  bool title = false;  // a page title or header: text clearly taller than the screen's usual text
};

// A ready scene as compare reads it: its UI blocks, with burned-in subtitles taken out (D-15).
struct ScreenText {
  std::int64_t scene_id = 0;
  int image_w = 0;
  int image_h = 0;
  std::vector<TextBlock> ui;
  std::vector<TextBlock> subtitles;  // never compared (D-15)
  std::vector<PictureScore> pictures;
};

// Normalizes the blocks and moves subtitle blocks out of `ui`. A subtitle is a block centred
// horizontally in the bottom band of the frame; the rule needs no pixels and never looks at
// what was heard, so narration cannot hide narration (D-15).
ScreenText read_screen(std::int64_t scene_id, const OcrResult& ocr);

// A UI block that is screen text rather than an icon read as a letter: at least 3 normalized
// characters (docs/decisions/ocr-recognition-cer.md: 1-2 character blocks are mostly icons).
bool counts_as_text(const TextBlock& block);

}  // namespace democue::compare
