#include "terms.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/speech.h"
#include "hangul.h"

namespace democue::compare {
namespace {

// Josa and the connective 지 ("남기지 않습니다"), longest first so "에서는" wins over "는".
constexpr auto kParticles = std::to_array<std::u32string_view>({
    U"에서는", U"에서도", U"으로는", U"에게는", U"까지는", U"부터는", U"에서", U"에게", U"한테",
    U"으로",   U"까지",   U"부터",   U"처럼",   U"보다",   U"마다",   U"에는", U"과는", U"와는",
    U"이나",   U"은",     U"는",     U"이",     U"가",     U"을",     U"를",   U"에",   U"로",
    U"와",     U"과",     U"의",     U"도",     U"만",     U"지",
});

// Endings of polite or connective predicates; a word ending so is a verb or adjective, which a
// screen rarely shows as written ("보여줘요", "고르면", "확인하고").
constexpr auto kPredicateEndings = std::to_array<std::u32string_view>({
    U"니다",
    U"요",
    U"다",
    U"까",
    U"고",
    U"면",
    U"서",
    U"며",
    U"도록",
    U"게",
    U"지만",
    U"는데",
});

// Nouns that end like a predicate.
constexpr auto kPredicateLookalikes = std::to_array<std::u32string_view>({
    U"화면",
    U"장면",
    U"가게",
    U"순서",
    U"문서",
    U"광고",
    U"최고",
    U"보고서",
    U"창고",
    U"재고",
    U"무게",
    U"필요",
    U"중요",
    U"주요",
});

// Adverbs, determiners and bound nouns that carry no screen content.
constexpr auto kStopwords = std::to_array<std::u32string_view>({
    U"지금",   U"바로", U"먼저", U"함께", U"더",   U"잘",   U"꼭",   U"늘",     U"또",
    U"다시",   U"이제", U"직접", U"따로", U"같은", U"다른", U"모든", U"그리고", U"하지만",
    U"그래서", U"또는", U"정말", U"아주", U"매우", U"조금", U"한눈", U"대로",   U"수",
    U"것",     U"때",   U"중",   U"후",   U"전",   U"등",   U"이번",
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
constexpr int kTailRieul = 8;  // ㄹ in the Unicode tail order (hangul.h)

bool ends_with_any(std::u32string_view word, std::span<const std::u32string_view> endings) {
  return std::ranges::any_of(endings, [&](std::u32string_view e) { return word.ends_with(e); });
}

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

// "-면" follows a vowel or a ㄹ stem ("만들면"; other stems take "-으면"), and "-서" follows
// "-아/어" or "-면" ("보면서"). After any other final consonant the word is a noun: 측면, 주문서.
bool final_consonant_rules_out_predicate(std::u32string_view word) {
  if (word.size() < kMinTermChars || !is_syllable(word.at(word.size() - 2))) {
    return false;
  }
  const char32_t before = word.at(word.size() - 2);
  const int tail = decompose(before).tail;
  if (word.ends_with(U'면')) {
    return tail != 0 && tail != kTailRieul;
  }
  return word.ends_with(U'서') && tail != 0 && before != U'면';
}

bool is_number(std::u32string_view word) {
  return !word.empty() && std::ranges::all_of(word, [](char32_t c) {
    return (c >= U'0' && c <= U'9') || c == U'.';
  });
}

// Strips one particle. A one-syllable particle is kept when it would leave one syllable ("속도"
// is a noun, not "속" + "도"); a longer one leaving one syllable marks a bound noun ("후에는").
// Returns empty for a word that is only a bound noun plus particle.
std::u32string strip_particle(std::u32string word) {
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

std::u32string term_of(std::u32string word) {
  if (has_digit(word)) {
    return strip_particle(std::move(word));
  }
  // A particle of two or more syllables goes first: "에서", "보다", "에게" end like the
  // predicates "-서", "-다", "-게", so "지도에서" would otherwise be dropped as a verb.
  const auto* long_particle = std::ranges::find_if(kParticles, [&](std::u32string_view p) {
    return p.size() > 1 && word.size() >= p.size() + kMinTermChars && word.ends_with(p);
  });
  if (long_particle != kParticles.end()) {
    word.resize(word.size() - long_particle->size());
  } else if (ends_with_any(word, kPredicateEndings) && !contains(kPredicateLookalikes, word) &&
             !final_consonant_rules_out_predicate(word)) {
    return {};
  }
  word = strip_particle(std::move(word));
  if (word.size() < kMinTermChars || contains(kStopwords, word)) {
    return {};
  }
  return word;
}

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
    const std::size_t first = i;
    // A numeral and its counter spoken as two words ("두 번" -> "2", "회") form one term.
    if (is_number(words.at(i)) && i + 1 < words.size() && is_counter_word(words.at(i + 1))) {
      words.at(i) += words.at(i + 1);
      ++i;
    }
    std::u32string term = term_of(std::move(words.at(first)));
    if (!term.empty()) {
      terms.push_back({
          .norm = std::move(term),
          .t_start_ms = heard.subspan(first).front().t_start_ms,
          .t_end_ms = heard.subspan(i).front().t_end_ms,
      });
    }
  }
  return terms;
}

}  // namespace democue::compare
