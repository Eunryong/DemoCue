#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/asr.h"
#include "democue/speech.h"

namespace democue {

namespace {

constexpr std::int64_t kMsPerWhisperUnit = 10;
constexpr std::size_t kMaxUtf8Length = 4;

// Bytes in a UTF-8 sequence that starts with `lead`; 0 for a continuation byte.
std::size_t sequence_length(unsigned char lead) {
  constexpr unsigned char kContinuationMask = 0xC0;
  constexpr unsigned char kContinuation = 0x80;
  constexpr unsigned char kThreeByteLead = 0xE0;
  constexpr unsigned char kFourByteLead = 0xF0;
  if ((lead & kContinuationMask) == kContinuation) {
    return 0;
  }
  if (lead < kContinuation) {
    return 1;
  }
  if (lead < kThreeByteLead) {
    return 2;
  }
  return lead < kFourByteLead ? 3 : kMaxUtf8Length;
}

// Length of `text` without a trailing sequence that a later token would have completed.
std::size_t complete_utf8_length(std::string_view text) {
  for (std::size_t back = 1; back <= kMaxUtf8Length && back <= text.size(); ++back) {
    const std::size_t lead = text.size() - back;
    const std::size_t length = sequence_length(static_cast<unsigned char>(text.at(lead)));
    if (length != 0) {
      return length > back ? lead : text.size();
    }
  }
  return text.size();
}

}  // namespace

std::vector<Word> group_words(std::span<const RawToken> tokens, std::int64_t origin_ms) {
  std::vector<Word> words;
  Word word;
  float prob_sum = 0;
  int count = 0;
  const auto flush = [&] {
    std::string& text = word.text;
    text.erase(0, text.find_first_not_of(' '));
    text.resize(complete_utf8_length(text));
    if (!text.empty()) {
      word.prob = prob_sum / static_cast<float>(count);
      words.push_back(std::move(word));
    }
    word = Word{};
    prob_sum = 0;
    count = 0;
  };
  for (const RawToken& token : tokens) {
    if (count > 0 && token.bytes.starts_with(' ')) {
      flush();
    }
    if (count == 0) {
      word.t_start_ms = origin_ms + (token.t0_cs * kMsPerWhisperUnit);
    }
    word.text += token.bytes;
    word.t_end_ms = origin_ms + (token.t1_cs * kMsPerWhisperUnit);
    prob_sum += token.prob;
    ++count;
  }
  if (count > 0) {
    flush();
  }
  return words;
}

}  // namespace democue
