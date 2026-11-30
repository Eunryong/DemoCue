#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "democue/ocr.h"

namespace democue::dev {

// One line of an eval/ground_truth/ocr label file, whitespace removed.
struct LabelLine {
  std::u32string text;
  bool key = false;  // "* " prefix: button, link, toggle label or status pill
};

// Counts for one image. CER is distance / label_chars; sums over images give the micro average.
struct ImageScore {
  std::size_t label_chars = 0;
  std::size_t distance = 0;  // label vs OCR, both in reading order
  // Each label line against its closest stretch of the OCR text, so line order and how lines are
  // split into blocks do not count; an OCR character matches at most one line for free.
  std::size_t recognition_distance = 0;
  std::size_t ocr_chars = 0;
  std::size_t noise_chars = 0;  // OCR characters no label line matched: icons, unlabelled text
  std::size_t key_total = 0;
  std::size_t key_recalled = 0;
};

ImageScore& operator+=(ImageScore& total, const ImageScore& image);

std::optional<std::u32string> decode_utf8(std::string_view utf8);

// Returns nullopt if the content is not valid UTF-8.
std::optional<std::vector<LabelLine>> parse_labels(std::string_view content);

// Indices of `blocks` grouped into lines by vertical overlap, lines top to bottom, left to right
// within a line.
std::vector<std::size_t> reading_order(const std::vector<OcrBlock>& blocks);

// Levenshtein distance over code points.
std::size_t edit_distance(std::u32string_view a, std::u32string_view b);

// `ocr_texts` are the decoded OCR block texts in reading order.
ImageScore score_image(const std::vector<LabelLine>& labels,
                       const std::vector<std::u32string>& ocr_texts);

// Nearest-rank percentile, p in (0, 100]. `values` must not be empty.
double percentile(std::vector<double> values, double p);

}  // namespace democue::dev
