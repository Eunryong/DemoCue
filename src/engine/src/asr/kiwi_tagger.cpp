#include <kiwi/capi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "democue/nouns.h"
#include "democue/shared/utf8.h"
#include "democue/speech.h"

namespace democue {

namespace {

// Common and proper nouns, foreign letters ("API") and hanja. Bound nouns (NNB) carry no screen
// content, and numerals (NR, SN) keep comparison 2's own number path.
constexpr std::array<std::string_view, 4> kNounTags{"NNG", "NNP", "SL", "SH"};

struct CloseResult {
  void operator()(kiwi_res* res) const { kiwi_res_close(res); }
};

[[noreturn]] void fail(const std::string& what) {
  const char* reason = kiwi_error();
  const std::string message = what + (reason != nullptr ? std::string(": ") + reason : "");
  kiwi_clear_error();
  throw std::runtime_error(message);
}

// The defaults of Kiwi's C++ AnalyzeOption, which its own CLI analyzes with.
kiwi_analyze_option_t analyze_option() {
  constexpr float kDialectCost = 3;
  constexpr float kTypoThreshold = 2.5F;
  return {
      .match_options = KIWI_MATCH_ALL_WITH_NORMALIZING | KIWI_MATCH_OOV_CHR_MODEL,
      .blocklist = nullptr,
      .open_ending = 0,
      .allowed_dialects = KIWI_DIALECT_STANDARD,
      .dialect_cost = kDialectCost,
      .typo_transformer = nullptr,
      .typo_threshold = kTypoThreshold,
  };
}

// Kiwi's positions count UTF-16 units: one per code point, two above the BMP.
std::uint32_t utf16_length(std::string_view utf8) {
  constexpr unsigned char kFourByteLead = 0xF0;
  std::uint32_t units = 0;
  for (const char c : utf8) {
    const auto byte = static_cast<unsigned char>(c);
    units += ((byte & kContinuationMask) != kContinuationTag ? 1U : 0U) +
             (byte >= kFourByteLead ? 1U : 0U);
  }
  return units;
}

}  // namespace

void KiwiTagger::Close::operator()(kiwi_s* kiwi) const { kiwi_close(kiwi); }

KiwiTagger::KiwiTagger(const std::filesystem::path& model_dir)
    : kiwi_(kiwi_init(model_dir.c_str(), 1, KIWI_BUILD_DEFAULT, KIWI_DIALECT_STANDARD)) {
  if (!kiwi_) {
    fail("cannot load Kiwi model " + model_dir.string());
  }
}

void KiwiTagger::tag(std::span<Word> words) const {
  std::string text;
  std::vector<std::uint32_t> starts;  // each word's first UTF-16 unit in `text`
  std::uint32_t length = 0;
  for (Word& w : words) {
    w.nouns.clear();
    if (!starts.empty()) {
      text += ' ';
      ++length;
    }
    starts.push_back(length);
    text += w.text;
    length += utf16_length(w.text);
  }
  if (words.empty()) {
    return;
  }
  const std::unique_ptr<kiwi_res, CloseResult> res(
      kiwi_analyze(kiwi_.get(), text.c_str(), 1, analyze_option(), nullptr));
  if (!res) {
    fail("Kiwi cannot analyze \"" + text + "\"");
  }
  const int tokens = kiwi_res_word_num(res.get(), 0);
  auto run = words.end();  // the word holding the noun run the last token belongs to; none
  for (int i = 0; i < tokens; ++i) {
    const std::string_view tag = kiwi_res_tag(res.get(), 0, i);
    if (std::ranges::find(kNounTags, tag) == kNounTags.end()) {
      run = words.end();
      continue;
    }
    const auto position = static_cast<std::uint32_t>(kiwi_res_position(res.get(), 0, i));
    const auto word =
        std::next(words.begin(), std::ranges::upper_bound(starts, position) - starts.begin() - 1);
    const char* form = kiwi_res_form(res.get(), 0, i);
    if (word == run) {
      word->nouns.back() += form;
    } else {
      word->nouns.emplace_back(form);
    }
    run = word;
  }
}

}  // namespace democue
