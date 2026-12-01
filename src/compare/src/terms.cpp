#include "terms.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/speech.h"

namespace democue::compare {
namespace {

// Josa and the connective 지 ("남기지 않습니다"), longest first so "에서는" wins over "는".
constexpr auto kParticles = std::to_array<std::u32string_view>({
    U"에서는", U"에서도", U"으로는", U"에게는", U"까지는", U"부터는", U"에서", U"에게", U"한테",
    U"으로",   U"까지",   U"부터",   U"처럼",   U"보다",   U"마다",   U"에는", U"과는", U"와는",
    U"이나",   U"은",     U"는",     U"이",     U"가",     U"을",     U"를",   U"에",   U"로",
    U"와",     U"과",     U"의",     U"도",     U"만",     U"지",
});

// Counters as normalize() writes them after a number (numbers.cpp kCounters, plus counts that
// table leaves as they are).
constexpr auto kCounters = std::to_array<std::u32string_view>({
    U"회",
    U"시간",
    U"시",
    U"분",
    U"초",
    U"원",
    U"개",
    U"명",
    U"건",
    U"곳",
    U"점",
    U"퍼센트",
    U"킬로미터",
});

constexpr std::size_t kMinTermChars = 2;

bool contains(std::span<const std::u32string_view> table, std::u32string_view word) {
  return std::ranges::find(table, word) != table.end();
}

bool has_digit(std::u32string_view word) {
  return std::ranges::any_of(word, [](char32_t c) { return c >= U'0' && c <= U'9'; });
}

// A counter alone or with a particle ("건이"); "시작" starts like "시" but is a word of its own.
bool is_counter_word(std::u32string_view word) {
  return std::ranges::any_of(kCounters, [&](std::u32string_view c) {
    return word.starts_with(c) &&
           (word.size() == c.size() || contains(kParticles, word.substr(c.size())));
  });
}

bool is_number(std::u32string_view word) {
  return !word.empty() && std::ranges::all_of(word, [](char32_t c) {
    return (c >= U'0' && c <= U'9') || c == U'.';
  });
}

// The term of a word holding digits: one particle stripped. A one-syllable particle is kept when
// it would leave one character ("3도" is three degrees, not "3" + "도"); a longer one leaving one
// character marks a bound noun. Returns empty for a word that is only a bound noun plus particle.
std::u32string number_term(std::u32string word) {
  const auto* particle = std::ranges::find_if(kParticles, [&](std::u32string_view p) {
    return word.size() > p.size() && word.ends_with(p);
  });
  if (particle == kParticles.end()) {
    return word;
  }
  const std::size_t rest = word.size() - particle->size();
  if (rest >= kMinTermChars) {
    word.resize(rest);
    return word;
  }
  return particle->size() == 1 ? word : std::u32string();
}

std::u32string normalized(const std::string& noun) { return normalize(std::span(&noun, 1)).chars; }

}  // namespace

std::vector<Term> content_terms(std::span<const Word> heard) {
  std::vector<std::string> texts;
  texts.reserve(heard.size());
  for (const Word& w : heard) {
    texts.push_back(w.text);
  }
  const NormText norm = normalize(texts);
  std::vector<std::u32string> words(heard.size());
  for (std::size_t k = 0; k < norm.chars.size(); ++k) {
    words.at(norm.src.at(k)) += norm.chars.at(k);
  }
  std::vector<Term> terms;
  for (std::size_t i = 0; i < words.size(); ++i) {
    const Word& word = *std::next(heard.begin(), static_cast<std::ptrdiff_t>(i));
    if (!has_digit(words.at(i))) {
      for (const std::string& noun : word.nouns) {
        std::u32string term = normalized(noun);
        if (term.size() >= kMinTermChars) {
          terms.push_back(
              {.norm = std::move(term), .t_start_ms = word.t_start_ms, .t_end_ms = word.t_end_ms});
        }
      }
      continue;
    }
    const std::size_t first = i;
    // A numeral and its counter spoken as two words ("두 번" -> "2", "회") form one term.
    if (is_number(words.at(i)) && i + 1 < words.size() && is_counter_word(words.at(i + 1))) {
      words.at(i) += words.at(i + 1);
      ++i;
    }
    std::u32string term = number_term(std::move(words.at(first)));
    if (!term.empty()) {
      terms.push_back({
          .norm = std::move(term),
          .t_start_ms = word.t_start_ms,
          .t_end_ms = heard.subspan(i).front().t_end_ms,
      });
    }
  }
  return terms;
}

}  // namespace democue::compare
