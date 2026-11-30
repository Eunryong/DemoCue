#pragma once

// Unicode Hangul syllable arithmetic (Unicode 15, section 3.12), the NFC subset comparison needs
// without ICU.
namespace democue::compare {

inline constexpr char32_t kSyllableFirst = 0xAC00;
inline constexpr char32_t kSyllableLast = 0xD7A3;
inline constexpr char32_t kLeadFirst = 0x1100;
inline constexpr char32_t kVowelFirst = 0x1161;
inline constexpr char32_t kTailBase = 0x11A7;  // tail index 0 means no final consonant
inline constexpr int kLeadCount = 19;
inline constexpr int kVowelCount = 21;
inline constexpr int kTailCount = 28;

struct Jamo {
  int lead;
  int vowel;
  int tail;
};

inline bool is_syllable(char32_t c) { return c >= kSyllableFirst && c <= kSyllableLast; }

inline Jamo decompose(char32_t syllable) {
  const auto index = static_cast<int>(syllable - kSyllableFirst);
  return {
      .lead = index / (kVowelCount * kTailCount),
      .vowel = (index / kTailCount) % kVowelCount,
      .tail = index % kTailCount,
  };
}

inline char32_t compose(Jamo j) {
  return kSyllableFirst + static_cast<char32_t>(((j.lead * kVowelCount) + j.vowel) * kTailCount) +
         static_cast<char32_t>(j.tail);
}

}  // namespace democue::compare
