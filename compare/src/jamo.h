#pragma once

#include <string>
#include <string_view>

namespace democue::compare {

// Hangul syllables split into lead, vowel and tail jamo; other chars kept as they are.
std::u32string jamo_of(std::u32string_view chars);

// design.md 7.1: sim(a, b) = 1 - lev_jamo(a, b) / max_len, over normalized chars.
double jamo_similarity(std::u32string_view a, std::u32string_view b);

// The best jamo similarity of `term` to any stretch of `text` (design.md 7.6 "부분 문자열"):
// 1 - (edit distance to the closest substring) / jamo length of the term. OCR blocks hold several
// words ("급가속 2회"), so the term may sit anywhere inside.
double substring_similarity(std::u32string_view term, std::u32string_view text);

}  // namespace democue::compare
