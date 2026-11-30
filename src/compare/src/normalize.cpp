#include "democue/compare/normalize.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hangul.h"
#include "numbers.h"

namespace democue::compare {
namespace {

constexpr char32_t kAsciiLimit = 0x80;
constexpr char32_t kContinuationMask = 0xC0;
constexpr char32_t kContinuationTag = 0x80;
constexpr char32_t kContinuationBits = 0x3F;
constexpr unsigned kContinuationShift = 6;
constexpr char32_t kSurrogateFirst = 0xD800;
constexpr char32_t kSurrogateLast = 0xDFFF;
constexpr char32_t kUnicodeLast = 0x10FFFF;
constexpr char32_t kFullwidthFirst = 0xFF01;
constexpr char32_t kFullwidthLast = 0xFF5E;
constexpr char32_t kFullwidthToAscii = 0xFEE0;
constexpr std::string_view kIdeographicSpace = "\u3000";
constexpr std::u32string_view kPercentWord = U"퍼센트";

// One multi-byte UTF-8 shape: lead byte pattern, total length, smallest code point it may encode.
struct Utf8Form {
  char32_t lead_mask;
  char32_t lead_tag;
  std::size_t length;
  char32_t min;
};
constexpr auto kUtf8Forms = std::to_array<Utf8Form>({
    {.lead_mask = 0xE0, .lead_tag = 0xC0, .length = 2, .min = 0x80},
    {.lead_mask = 0xF0, .lead_tag = 0xE0, .length = 3, .min = 0x800},
    {.lead_mask = 0xF8, .lead_tag = 0xF0, .length = 4, .min = 0x10000},
});

struct Decoded {
  char32_t cp = 0;
  std::size_t length = 0;  // 0: not shortest-form UTF-8 of a scalar value
};

Decoded decode_one(std::string_view s) {
  const auto lead = static_cast<char32_t>(static_cast<unsigned char>(s.front()));
  if (lead < kAsciiLimit) {
    return {.cp = lead, .length = 1};
  }
  const auto* form = std::ranges::find_if(
      kUtf8Forms, [lead](const Utf8Form& f) { return (lead & f.lead_mask) == f.lead_tag; });
  if (form == kUtf8Forms.end() || s.size() < form->length) {
    return {};
  }
  char32_t cp = lead & ~form->lead_mask;
  for (const char c : s.substr(1, form->length - 1)) {
    const auto byte = static_cast<char32_t>(static_cast<unsigned char>(c));
    if ((byte & kContinuationMask) != kContinuationTag) {
      return {};
    }
    cp = (cp << kContinuationShift) | (byte & kContinuationBits);
  }
  if (cp < form->min || cp > kUnicodeLast || (cp >= kSurrogateFirst && cp <= kSurrogateLast)) {
    return {};
  }
  return {.cp = cp, .length = form->length};
}

void append_utf8(std::string& out, char32_t cp) {
  if (cp < kAsciiLimit) {
    out += static_cast<char>(cp);
    return;
  }
  std::size_t k = 0;
  while (k + 1 < kUtf8Forms.size() && cp >= kUtf8Forms.at(k + 1).min) {
    ++k;
  }
  const Utf8Form& form = kUtf8Forms.at(k);
  const std::size_t tail = form.length - 1;
  out += static_cast<char>(form.lead_tag | (cp >> (kContinuationShift * tail)));
  for (std::size_t i = tail; i-- > 0;) {
    out += static_cast<char>(kContinuationTag |
                             ((cp >> (kContinuationShift * i)) & kContinuationBits));
  }
}

char32_t fold(char32_t c) {
  if (c >= kFullwidthFirst && c <= kFullwidthLast) {
    c -= kFullwidthToAscii;
  }
  if (c >= U'A' && c <= U'Z') {
    c += U'a' - U'A';
  }
  return c;
}

bool is_lead_jamo(char32_t c) { return c >= kLeadFirst && c < kLeadFirst + kLeadCount; }
bool is_vowel_jamo(char32_t c) { return c >= kVowelFirst && c < kVowelFirst + kVowelCount; }
bool is_tail_jamo(char32_t c) { return c > kTailBase && c < kTailBase + kTailCount; }
bool is_digit(char32_t c) { return c >= U'0' && c <= U'9'; }
bool is_kept(char32_t c) { return is_syllable(c) || (c >= U'a' && c <= U'z') || is_digit(c); }

// Composes conjoining jamo into the preceding char where NFC would; returns false if c is not one.
bool compose_into(std::u32string& out, char32_t c) {
  if (out.empty()) {
    return false;
  }
  char32_t& prev = out.back();
  if (is_vowel_jamo(c) && is_lead_jamo(prev)) {
    prev = compose({
        .lead = static_cast<int>(prev - kLeadFirst),
        .vowel = static_cast<int>(c - kVowelFirst),
        .tail = 0,
    });
    return true;
  }
  if (is_tail_jamo(c) && is_syllable(prev) && decompose(prev).tail == 0) {
    prev += c - kTailBase;
    return true;
  }
  return false;
}

// '%' becomes a word so "78%" meets "칠십팔 퍼센트". A decimal point stays: "2.5초" is not "25초".
std::u32string clean_word(std::string_view word) {
  std::u32string out;
  while (!word.empty()) {
    const Decoded d = decode_one(word);
    word.remove_prefix(std::max<std::size_t>(d.length, 1));
    if (d.length == 0) {
      continue;
    }
    const char32_t c = fold(d.cp);
    if (compose_into(out, c)) {
      continue;
    }
    if (c == U'%') {
      out += kPercentWord;
    } else if (is_kept(c) || is_lead_jamo(c) ||
               (c == U'.' && !out.empty() && is_digit(out.back()))) {
      out += c;
    }
  }
  std::erase_if(out, is_lead_jamo);
  for (std::size_t k = out.size(); k-- > 0;) {
    if (out.at(k) == U'.' && (k + 1 == out.size() || !is_digit(out.at(k + 1)))) {
      out.erase(k, 1);
    }
  }
  return out;
}

// Bytes of the whitespace at the start of text, 0 if none.
std::size_t space_length(std::string_view text) {
  if (text.starts_with(kIdeographicSpace)) {
    return kIdeographicSpace.size();
  }
  const char c = text.front();
  const bool ascii_space =
      c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
  return ascii_space ? 1 : 0;
}

}  // namespace

NormText normalize(std::span<const std::string> words) {
  std::vector<std::u32string> cleaned;
  cleaned.reserve(words.size());
  for (const std::string& word : words) {
    cleaned.push_back(clean_word(word));
  }
  unify_numbers(cleaned);
  NormText out;
  std::uint32_t i = 0;
  for (const std::u32string& word : cleaned) {
    out.chars += word;
    out.src.insert(out.src.end(), word.size(), i++);
  }
  return out;
}

std::string to_utf8(std::u32string_view chars) {
  std::string out;
  for (const char32_t c : chars) {
    append_utf8(out, c);
  }
  return out;
}

std::string normalize_text(std::string_view text) {
  return to_utf8(normalize(split_words(text)).chars);
}

std::vector<std::string> split_words(std::string_view text) {
  std::vector<std::string> words;
  std::string current;
  while (!text.empty()) {
    const std::size_t space = space_length(text);
    if (space == 0) {
      current += text.front();
      text.remove_prefix(1);
      continue;
    }
    if (!current.empty()) {
      words.push_back(std::move(current));
      current.clear();
    }
    text.remove_prefix(space);
  }
  if (!current.empty()) {
    words.push_back(std::move(current));
  }
  return words;
}

}  // namespace democue::compare
