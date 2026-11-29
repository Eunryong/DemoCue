#include "lists.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <utility>
#include <vector>

#include "democue/compare/snapshot.h"
#include "screen.h"

namespace democue::compare {
namespace {

// Tolerances measured on the car tune set (D-8): the 10 car shots and the car E4 screens.
// List column: left edges within 0.5% of the width (10 px at 1920). The car E4 event columns align
// within 2 px; the car report's indented summary (x 114) stays apart from its text column (x 95).
constexpr double kColumnAlign = 0.005;
constexpr std::size_t kMinListItems = 3;  // design.md 7.8 "반복": two rows are a pair, not a list
// Row gaps within 20% of the list's first gap. Car E4 event rows are 80-82 px apart; two-line
// description columns alternate 29 and 52 px and must not read as a list.
constexpr double kPitchTolerance = 0.2;
// Row heights within 1.3x of the first row. Car list rows are 21-28 px; a 12 px caption under a
// 25 px row ends the list.
constexpr double kHeightRatio = 1.3;
constexpr double kRowOverlap = 0.5;  // same row: overlap at least half the shorter box

int limit_y(const ScreenText& screen) {
  int limit = screen.image_h;
  for (const TextBlock& s : screen.subtitles) {
    limit = std::min(limit, s.box.y);
  }
  return limit;
}

List make_list(const ScreenText& screen, std::span<const std::size_t> column) {
  List list;
  for (const std::size_t member : column) {
    const Box& box = screen.ui.at(member).box;
    std::vector<std::size_t> item{member};
    for (std::size_t k = 0; k < screen.ui.size(); ++k) {
      const Box& other = screen.ui.at(k).box;
      if (other.x >= box.x + box.w && same_row(box, other)) {
        item.push_back(k);
      }
    }
    list.items.push_back(std::move(item));
  }
  // Truncated when the next row would not fit above the frame bottom or the subtitles.
  const Box& first = screen.ui.at(column.front()).box;
  const Box& last = screen.ui.at(column.back()).box;
  const int pitch = screen.ui.at(column.subspan(1).front()).box.y - first.y;
  list.truncated = last.y + pitch + last.h > limit_y(screen);
  return list;
}

bool continues_run(const Box& first, const Box& second, const Box& prev, const Box& cur) {
  const int pitch = second.y - first.y;
  const bool similar_height = std::max(first.h, cur.h) <= kHeightRatio * std::min(first.h, cur.h);
  const bool steady = std::abs(cur.y - prev.y - pitch) <= kPitchTolerance * pitch;
  return similar_height && pitch > first.h && steady;
}

// Splits one column, top to bottom, into runs of rows with one height and one pitch.
void add_runs(const ScreenText& screen, std::vector<std::size_t> column, std::vector<List>& lists) {
  std::ranges::sort(column, {}, [&](std::size_t k) { return screen.ui.at(k).box.y; });
  const auto box = [&](std::size_t pos) -> const Box& { return screen.ui.at(column.at(pos)).box; };
  std::size_t start = 0;
  while (start + 1 < column.size()) {
    std::size_t end = start + 1;
    while (end < column.size() &&
           continues_run(box(start), box(start + 1), box(end - 1), box(end))) {
      ++end;
    }
    if (end - start >= kMinListItems) {
      lists.push_back(make_list(screen, std::span(column).subspan(start, end - start)));
      start = end;
    } else {
      ++start;
    }
  }
}

}  // namespace

bool same_row(const Box& a, const Box& b) {
  const int overlap = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
  return overlap >= kRowOverlap * std::min(a.h, b.h);
}

std::vector<List> find_lists(const ScreenText& screen) {
  std::vector<std::size_t> text;
  for (std::size_t k = 0; k < screen.ui.size(); ++k) {
    if (counts_as_text(screen.ui.at(k))) {
      text.push_back(k);
    }
  }
  std::ranges::sort(text, {}, [&](std::size_t k) { return screen.ui.at(k).box.x; });
  std::vector<List> lists;
  std::vector<std::size_t> column;
  for (const std::size_t k : text) {
    if (!column.empty() &&
        screen.ui.at(k).box.x - screen.ui.at(column.back()).box.x > kColumnAlign * screen.image_w) {
      add_runs(screen, std::exchange(column, {}), lists);
    }
    column.push_back(k);
  }
  add_runs(screen, std::move(column), lists);
  return lists;
}

}  // namespace democue::compare
