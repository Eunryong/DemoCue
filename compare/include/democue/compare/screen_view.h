#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"

namespace democue::compare {

enum class Role : std::uint8_t { kUi, kSubtitle };  // design.md 6.2 role, D-15

struct ViewBlock {
  std::size_t index = 0;  // in OcrResult::blocks; the block id is "{scene_id}:{index}" (6.2)
  // Reading-order line, top to bottom: blocks whose vertical centres lie within half the smaller
  // block height of the block above them share its line.
  int line_index = 0;
  Role role = Role::kUi;
  std::string text;     // as OCR read it
  std::u32string norm;  // normalize() of text (7.1)
  float confidence = 0;
  Box box;
};

// A ready scene as observe, wait-change, check and report show it.
struct ScreenView {
  std::int64_t scene_id = 0;
  std::vector<ViewBlock> blocks;  // reading order: by line, left to right inside a line
  std::string full_text;          // every block's text in reading order, joined by spaces
  std::vector<ConsistencyFinding> findings;  // check_consistency of the scene (7.8)
};

// The scene's blocks with their reading order, line and role, and its consistency findings.
ScreenView view_screen(std::int64_t scene_id, const OcrResult& ocr, const Thresholds& thresholds);

// The first `limit` UI texts in OCR detection order, as report.json's screen_top_text has listed
// them since stage 5 (check scenes[].top_text, wait-change last_observed).
std::vector<std::string> top_text(const ScreenView& view, std::size_t limit);

enum class TextMatchMode : std::uint8_t { kContains, kExact, kRegex, kFuzzy };

// design.md 8.6 --min-similarity default.
inline constexpr double kDefaultMinSimilarity = 0.85;

// design.md 8.6 --text-appears.
struct TextQuery {
  std::string text;
  TextMatchMode mode = TextMatchMode::kFuzzy;
  double min_similarity = kDefaultMinSimilarity;  // fuzzy only
  std::optional<Box> region;                      // a block counts when its centre lies inside
  bool include_subtitles = false;
};

struct TextMatch {
  std::size_t block = 0;  // ViewBlock::index
  std::string text;
  double similarity = 0;  // 1 for contains, exact and regex
  Box box;
};

// The best block for the query: highest similarity, then earliest in reading order. contains and
// exact compare normalized text (7.1); regex searches the OCR text with an ECMAScript std::regex
// and throws std::regex_error for a bad pattern; fuzzy is comparison 2's jamo substring
// similarity, at least min_similarity.
std::optional<TextMatch> find_text(const ScreenView& view, const TextQuery& query);

}  // namespace democue::compare
