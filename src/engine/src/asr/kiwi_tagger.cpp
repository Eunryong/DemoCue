#include <kiwi/capi.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "democue/morphs.h"
#include "democue/shared/utf8.h"
#include "democue/speech.h"

namespace democue {

namespace {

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

// Kiwi's positions count UTF-16 units: one per code point, two above the BMP. Appends to `units`
// the UTF-16 offset in the joined text of each code point of `utf8`, starting at `at`; returns the
// offset just past it.
std::uint32_t add_code_points(std::string_view utf8, std::uint32_t at,
                              std::vector<std::uint32_t>& units) {
  constexpr unsigned char kFourByteLead = 0xF0;
  for (const char c : utf8) {
    const auto byte = static_cast<unsigned char>(c);
    if ((byte & kContinuationMask) != kContinuationTag) {
      units.push_back(at);
      at += byte >= kFourByteLead ? 2U : 1U;
    }
  }
  return at;
}

// Each word's code points by their UTF-16 offsets in the words joined by single spaces.
struct Joined {
  std::string text;
  std::vector<std::uint32_t> starts;              // each word's first offset
  std::vector<std::vector<std::uint32_t>> units;  // units[w][k]: offset of word w's code point k
};

Joined join(std::span<const Word> words) {
  Joined j;
  std::uint32_t at = 0;
  for (const Word& w : words) {
    if (!j.text.empty()) {
      j.text += ' ';
      ++at;
    }
    j.starts.push_back(at);
    j.text += w.text;
    at = add_code_points(w.text, at, j.units.emplace_back());
  }
  return j;
}

// The code point of `units` (one word's) at or after UTF-16 offset `at`.
std::int32_t code_point_at(const std::vector<std::uint32_t>& units, std::uint32_t at) {
  return static_cast<std::int32_t>(std::ranges::lower_bound(units, at) - units.begin());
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
  for (Word& w : words) {
    w.morphs.clear();
  }
  if (words.empty()) {
    return;
  }
  const Joined joined = join(words);
  const std::unique_ptr<kiwi_res, CloseResult> res(
      kiwi_analyze(kiwi_.get(), joined.text.c_str(), 1, analyze_option(), nullptr));
  if (!res) {
    fail("Kiwi cannot analyze \"" + joined.text + "\"");
  }
  const int tokens = kiwi_res_word_num(res.get(), 0);
  for (int i = 0; i < tokens; ++i) {
    const auto position = static_cast<std::uint32_t>(kiwi_res_position(res.get(), 0, i));
    const auto length = static_cast<std::uint32_t>(kiwi_res_length(res.get(), 0, i));
    // A morpheme belongs to the word its first unit is in, and is cut off at that word's end.
    const auto w = static_cast<std::size_t>(std::ranges::upper_bound(joined.starts, position) -
                                            joined.starts.begin() - 1);
    const std::vector<std::uint32_t>& units = joined.units.at(w);
    words.subspan(w).front().morphs.push_back({
        .form = kiwi_res_form(res.get(), 0, i),
        .tag = kiwi_res_tag(res.get(), 0, i),
        .begin = code_point_at(units, position),
        .end = code_point_at(units, position + length),
    });
  }
}

}  // namespace democue
