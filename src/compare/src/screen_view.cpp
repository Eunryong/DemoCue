#include "democue/compare/screen_view.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <regex>
#include <string>
#include <tuple>
#include <vector>

#include "consistency.h"
#include "democue/compare/normalize.h"
#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "jamo.h"
#include "screen.h"

namespace democue::compare {
namespace {

ViewBlock view_block(const TextBlock& block, Role role) {
  return {
      .index = block.index,
      .line_index = 0,
      .role = role,
      .text = block.text,
      .norm = block.norm,
      .confidence = block.confidence,
      .box = block.box,
  };
}

// Doubled coordinates keep centres and half heights integral.
int centre_y2(const Box& box) { return (2 * box.y) + box.h; }

// Sorts `blocks` into reading order and numbers their lines.
void read_in_order(std::vector<ViewBlock>& blocks) {
  std::ranges::sort(blocks, {}, [](const ViewBlock& b) {
    return std::tuple(centre_y2(b.box), b.box.x, b.index);
  });
  for (std::size_t k = 1; k < blocks.size(); ++k) {
    const Box& above = blocks.at(k - 1).box;
    const Box& box = blocks.at(k).box;
    const bool same_line = centre_y2(box) - centre_y2(above) <= std::min(box.h, above.h);
    blocks.at(k).line_index = blocks.at(k - 1).line_index + (same_line ? 0 : 1);
  }
  std::ranges::sort(blocks, {},
                    [](const ViewBlock& b) { return std::tuple(b.line_index, b.box.x, b.index); });
}

bool centred_in(const Box& box, const Box& region) {
  const int cx2 = (2 * box.x) + box.w;
  const int cy2 = centre_y2(box);
  return cx2 >= 2 * region.x && cx2 <= 2 * (region.x + region.w) && cy2 >= 2 * region.y &&
         cy2 <= 2 * (region.y + region.h);
}

bool searched(const ViewBlock& block, const TextQuery& query) {
  return (query.include_subtitles || block.role == Role::kUi) &&
         (!query.region || centred_in(block.box, *query.region));
}

// `norm` is the normalized query and `pattern` the compiled regex (regex mode only), both made
// once per view.
std::optional<double> similarity(const ViewBlock& block, const TextQuery& query,
                                 const std::u32string& norm, const std::regex& pattern) {
  switch (query.mode) {
    case TextMatchMode::kContains:
      return block.norm.find(norm) != std::u32string::npos ? std::optional(1.0) : std::nullopt;
    case TextMatchMode::kExact:
      return block.norm == norm ? std::optional(1.0) : std::nullopt;
    case TextMatchMode::kRegex:
      return std::regex_search(block.text, pattern) ? std::optional(1.0) : std::nullopt;
    case TextMatchMode::kFuzzy:
      break;
  }
  const double sim = substring_similarity(norm, block.norm);
  return sim >= query.min_similarity ? std::optional(sim) : std::nullopt;
}

}  // namespace

ScreenView view_screen(std::int64_t scene_id, const OcrResult& ocr, const Thresholds& thresholds) {
  const ScreenText screen = read_screen(scene_id, ocr);
  ScreenView view{
      .scene_id = scene_id,
      .blocks = {},
      .full_text = {},
      .findings = check_consistency(screen, thresholds),
  };
  for (const TextBlock& block : screen.ui) {
    view.blocks.push_back(view_block(block, Role::kUi));
  }
  for (const TextBlock& block : screen.subtitles) {
    view.blocks.push_back(view_block(block, Role::kSubtitle));
  }
  read_in_order(view.blocks);
  for (const ViewBlock& block : view.blocks) {
    view.full_text += view.full_text.empty() ? "" : " ";
    view.full_text += block.text;
  }
  return view;
}

std::vector<std::string> top_text(const ScreenView& view, std::size_t limit) {
  std::vector<const ViewBlock*> ui;
  for (const ViewBlock& block : view.blocks) {
    if (block.role == Role::kUi) {
      ui.push_back(&block);
    }
  }
  std::ranges::sort(ui, {}, [](const ViewBlock* b) { return b->index; });
  std::vector<std::string> out;
  for (const ViewBlock* block : ui | std::views::take(limit)) {
    out.push_back(block->text);
  }
  return out;
}

std::optional<TextMatch> find_text(const ScreenView& view, const TextQuery& query) {
  const std::u32string norm = normalize(split_words(query.text)).chars;
  const std::regex pattern = query.mode == TextMatchMode::kRegex
                                 ? std::regex(query.text, std::regex::ECMAScript)
                                 : std::regex();
  std::optional<TextMatch> best;
  for (const ViewBlock& block : view.blocks) {
    const std::optional<double> sim =
        searched(block, query) ? similarity(block, query, norm, pattern) : std::nullopt;
    if (sim && (!best || *sim > best->similarity)) {
      best =
          TextMatch{.block = block.index, .text = block.text, .similarity = *sim, .box = block.box};
    }
  }
  return best;
}

}  // namespace democue::compare
