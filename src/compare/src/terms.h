#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "democue/speech.h"

namespace democue::compare {

// A content term (design.md 7.3) and when it was heard.
struct Term {
  std::u32string norm;  // normalized (7.1), particles cut
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
};

// Content terms of heard words, in heard order: each word normalized (numbers unified across the
// words, so "두 번" is "2회"), the particles Kiwi found at its end cut off as spoken ("지도에서" ->
// 지도, D-7), predicates and function words dropped. An English word, which Kiwi tags only as SL,
// loses a clitic after an apostrophe ("there's" -> there) and English function words, and a number
// word becomes digits. A word holding digits is always a term. A word without morphemes, as in logs
// from before tagging, gives no term.
std::vector<Term> content_terms(std::span<const Word> heard);

}  // namespace democue::compare
