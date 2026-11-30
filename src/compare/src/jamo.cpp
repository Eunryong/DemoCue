#include "jamo.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "hangul.h"

namespace democue::compare {

std::u32string jamo_of(std::u32string_view chars) {
  std::u32string out;
  for (const char32_t c : chars) {
    if (!is_syllable(c)) {
      out += c;
      continue;
    }
    const Jamo j = decompose(c);
    out += kLeadFirst + static_cast<char32_t>(j.lead);
    out += kVowelFirst + static_cast<char32_t>(j.vowel);
    if (j.tail != 0) {
      out += kTailBase + static_cast<char32_t>(j.tail);
    }
  }
  return out;
}

namespace {

std::size_t levenshtein(std::u32string_view a, std::u32string_view b) {
  std::vector<std::size_t> row(b.size() + 1);
  for (std::size_t j = 0; j < row.size(); ++j) {
    row.at(j) = j;
  }
  for (std::size_t i = 1; i <= a.size(); ++i) {
    std::size_t diagonal = row.at(0);
    row.at(0) = i;
    for (std::size_t j = 1; j <= b.size(); ++j) {
      const std::size_t above = row.at(j);
      row.at(j) = std::min({
          above + 1,
          row.at(j - 1) + 1,
          diagonal + static_cast<std::size_t>(a.at(i - 1) != b.at(j - 1)),
      });
      diagonal = above;
    }
  }
  return row.back();
}

}  // namespace

double jamo_similarity(std::u32string_view a, std::u32string_view b) {
  const std::u32string x = jamo_of(a);
  const std::u32string y = jamo_of(b);
  const std::size_t longest = std::max(x.size(), y.size());
  return longest == 0
             ? 1.0
             : 1.0 - (static_cast<double>(levenshtein(x, y)) / static_cast<double>(longest));
}

double substring_similarity(std::u32string_view term, std::u32string_view text) {
  const std::u32string x = jamo_of(term);
  const std::u32string y = jamo_of(text);
  if (x.empty()) {
    return 1.0;
  }
  // Sellers: edit distance with a free start and end in `text`.
  std::vector<std::size_t> column(x.size() + 1);
  for (std::size_t i = 0; i < column.size(); ++i) {
    column.at(i) = i;
  }
  std::size_t best = column.back();
  for (const char32_t c : y) {
    std::size_t diagonal = column.at(0);
    column.at(0) = 0;
    for (std::size_t i = 1; i <= x.size(); ++i) {
      const std::size_t left = column.at(i);
      column.at(i) = std::min({
          left + 1,
          column.at(i - 1) + 1,
          diagonal + static_cast<std::size_t>(x.at(i - 1) != c),
      });
      diagonal = left;
    }
    best = std::min(best, column.back());
  }
  return 1.0 - (static_cast<double>(best) / static_cast<double>(x.size()));
}

}  // namespace democue::compare
