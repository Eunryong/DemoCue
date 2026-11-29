#pragma once

#include <cstddef>
#include <vector>

#include "democue/compare/snapshot.h"
#include "screen.h"

namespace democue::compare {

struct List {
  // Per row: the block in the list column, then the blocks right of it on the same row.
  std::vector<std::vector<std::size_t>> items;
  bool truncated = false;
};

// Two boxes on one row: they overlap vertically by at least half the shorter one.
bool same_row(const Box& a, const Box& b);

// Lists are left-aligned columns of text blocks (design.md 7.8 "같은 x 정렬·일정 줄 간격").
std::vector<List> find_lists(const ScreenText& screen);

}  // namespace democue::compare
