#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "democue/speech.h"

namespace democue::compare {

// A content term (design.md 7.3) and when it was heard.
struct Term {
  std::u32string norm;  // normalized (7.1)
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
};

// Content terms of heard words, in heard order: the nouns Kiwi tagged in each word (D-7), each
// normalized, of two characters or more. A word holding digits once normalized (numbers unified
// across the words, so "두 번" is "2회") is a term instead, with one trailing particle stripped.
// A word without nouns, as in logs from before tagging, gives no term.
std::vector<Term> content_terms(std::span<const Word> heard);

}  // namespace democue::compare
