#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "democue/speech.h"

namespace democue::compare {

// A content term (design.md 7.3) and when it was heard.
struct Term {
  std::u32string norm;  // normalized (7.1), particle stripped
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
};

// Content terms of heard words, in heard order: each word normalized (numbers unified across the
// words, so "두 번" is "2회"), one trailing particle stripped, predicates and function words
// dropped. A word holding digits is always a term. No morphological analyzer (D-7), so the tables
// are a heuristic: "도착 후에는 점수만 남기지 않습니다" gives 도착, 점수, 남기.
std::vector<Term> content_terms(std::span<const Word> heard);

}  // namespace democue::compare
