#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace democue::compare {

// A word sequence as one space-free character stream, so spacing differences ("추천해 줘요" vs
// "추천해줘요") cannot reach the aligner (design.md 7.1). chars holds Hangul syllables, a-z and
// 0-9.
struct NormText {
  std::u32string chars;
  std::vector<std::uint32_t> src;  // src[k]: index of the input word chars[k] came from
};

// Normalizes UTF-8 words as one text (design.md 7.1, D-7 number rules); invalid UTF-8 is dropped.
NormText normalize(std::span<const std::string> words);

// normalize() of the whitespace-split text, encoded back to UTF-8.
std::string normalize_text(std::string_view text);

// Encodes normalized chars back to UTF-8.
std::string to_utf8(std::u32string_view chars);

// Splits UTF-8 text on ASCII whitespace and the ideographic space U+3000.
std::vector<std::string> split_words(std::string_view text);

}  // namespace democue::compare
