#include "screen.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/compare/snapshot.h"

namespace democue::compare {
namespace {

// Measured on the 30 synthetic shots and the 26 owner demo frames (eval/datasets, stage 5): every
// subtitle centre sits at 92-96% of the height and within 0.2% of the width from the middle, every
// other block with a centre below 85% is at least 3% off the middle. Narrowest subtitle: 20%.
constexpr double kSubtitleBand = 0.85;      // centre below this share of the height
constexpr double kSubtitleCentring = 0.02;  // |centre - middle| within this share of the width
constexpr double kSubtitleMinWidth = 0.10;  // wider than a centred icon or page dot
constexpr std::size_t kMinTextChars = 3;
// Draft: a header line is at least this many times the median UI text height of its screen.
constexpr double kTitleHeightRatio = 1.4;

bool is_subtitle(const Box& box, int image_w, int image_h) {
  // Doubled coordinates keep centres integral.
  const int cx2 = (2 * box.x) + box.w;
  const int cy2 = (2 * box.y) + box.h;
  return cy2 >= 2 * kSubtitleBand * image_h &&
         std::abs(cx2 - image_w) <= 2 * kSubtitleCentring * image_w &&
         box.w >= kSubtitleMinWidth * image_w;
}

}  // namespace

ScreenText read_screen(std::int64_t scene_id, const OcrResult& ocr) {
  ScreenText out;
  out.scene_id = scene_id;
  out.image_w = ocr.image_w;
  out.image_h = ocr.image_h;
  out.pictures = ocr.pictures;
  for (std::size_t i = 0; i < ocr.blocks.size(); ++i) {
    const ScreenBlock& b = ocr.blocks.at(i);
    TextBlock block{
        .index = i,
        .text = b.text,
        .norm = normalize(split_words(b.text)).chars,
        .confidence = b.confidence,
        .box = b.box,
    };
    auto& into = is_subtitle(b.box, ocr.image_w, ocr.image_h) ? out.subtitles : out.ui;
    into.push_back(std::move(block));
  }
  std::vector<int> heights;
  heights.reserve(out.ui.size());
  for (const TextBlock& b : out.ui) {
    heights.push_back(b.box.h);
  }
  if (!heights.empty()) {
    std::ranges::nth_element(heights,
                             heights.begin() + static_cast<std::ptrdiff_t>(heights.size() / 2));
    const double median = heights.at(heights.size() / 2);
    for (TextBlock& b : out.ui) {
      b.title = b.box.h >= kTitleHeightRatio * median && counts_as_text(b);
    }
  }
  return out;
}

bool counts_as_text(const TextBlock& block) { return block.norm.size() >= kMinTextChars; }

}  // namespace democue::compare
