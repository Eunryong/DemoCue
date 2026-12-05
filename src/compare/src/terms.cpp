#include "terms.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/shared/utf8.h"
#include "democue/speech.h"
#include "hangul.h"

namespace democue::compare {
namespace {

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
    U"다가",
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

// English function words, light verbs and contraction stems ("don't" -> don) as normalize() writes
// them: like kStopwords and predicates, they carry no screen content. Directions ("back", "up")
// stay, as buttons show them.
constexpr auto kEnglishStopwords = std::to_array<std::u32string_view>({
    U"an",    U"the",   U"this",   U"that",    U"these", U"those", U"me",   U"my",    U"we",
    U"us",    U"our",   U"you",    U"your",    U"he",    U"him",   U"his",  U"she",   U"her",
    U"it",    U"its",   U"they",   U"them",    U"their", U"there", U"here", U"what",  U"which",
    U"who",   U"when",  U"where",  U"why",     U"how",   U"and",   U"or",   U"but",   U"so",
    U"if",    U"then",  U"than",   U"because", U"as",    U"of",    U"in",   U"on",    U"at",
    U"to",    U"for",   U"from",   U"with",    U"by",    U"about", U"into", U"onto",  U"through",
    U"is",    U"am",    U"are",    U"was",     U"were",  U"be",    U"been", U"being", U"have",
    U"has",   U"had",   U"do",     U"does",    U"did",   U"done",  U"will", U"would", U"can",
    U"could", U"shall", U"should", U"may",     U"might", U"must",  U"not",  U"no",    U"just",
    U"also",  U"now",   U"very",   U"really",  U"too",   U"only",  U"even", U"still", U"again",
    U"all",   U"any",   U"some",   U"each",    U"every", U"both",  U"let",  U"lets",  U"go",
    U"goes",  U"going", U"went",   U"get",     U"gets",  U"got",   U"take", U"takes", U"took",
    U"make",  U"makes", U"made",   U"see",     U"sees",  U"saw",   U"don",  U"doesn", U"didn",
    U"isn",   U"aren",  U"wasn",   U"won",     U"ok",    U"okay",  U"one",
});

// English number words as digits, so "seven" heard matches 7 shown, as normalize() unifies Korean
// numerals (D-7 number rules). "one" is mostly a pronoun ("this one") and is a stopword instead.
constexpr auto kEnglishNumbers =
    std::to_array<std::pair<std::u32string_view, std::u32string_view>>({
        {U"zero", U"0"},       {U"two", U"2"},       {U"three", U"3"},     {U"four", U"4"},
        {U"five", U"5"},       {U"six", U"6"},       {U"seven", U"7"},     {U"eight", U"8"},
        {U"nine", U"9"},       {U"ten", U"10"},      {U"eleven", U"11"},   {U"twelve", U"12"},
        {U"thirteen", U"13"},  {U"fourteen", U"14"}, {U"fifteen", U"15"},  {U"sixteen", U"16"},
        {U"seventeen", U"17"}, {U"eighteen", U"18"}, {U"nineteen", U"19"}, {U"twenty", U"20"},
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

// Kiwi's punctuation tags: whisper leaves quotes, commas and full stops on its words.
constexpr auto kSymbolTags = std::to_array<std::string_view>({
    "SF",
    "SP",
    "SS",
    "SSO",
    "SSC",
    "SE",
    "SO",
    "SW",
});

// The quotes Kiwi splits an apostrophe off as ("condition's" = condition ' s).
constexpr auto kQuoteTags = std::to_array<std::string_view>({"SS", "SSO", "SSC"});

constexpr std::size_t kMinTermChars = 2;
constexpr int kTailRieul = 8;  // ㄹ in the Unicode tail order (hangul.h)

bool ends_with_any(std::u32string_view word, std::span<const std::u32string_view> endings) {
  return std::ranges::any_of(endings, [&](std::u32string_view e) { return word.ends_with(e); });
}

bool contains(std::span<const std::u32string_view> table, std::u32string_view word) {
  return std::ranges::find(table, word) != table.end();
}

bool has_tag(std::span<const std::string_view> tags, const Morph& m) {
  return std::ranges::find(tags, m.tag) != tags.end();
}

// JKS, JKC, JKG, JKO, JKB, JKV, JKQ, JX and JC.
bool is_particle(const Morph& m) { return m.tag.starts_with('J'); }

bool has_digit(std::u32string_view word) {
  return std::ranges::any_of(word, [](char32_t c) { return c >= U'0' && c <= U'9'; });
}

bool is_number(std::u32string_view word) {
  return !word.empty() && std::ranges::all_of(word, [](char32_t c) {
    return (c >= U'0' && c <= U'9') || c == U'.';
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

// Where the particles Kiwi found at the end of a word start, in code points of its text
// (punctuation after them aside); none when it ends in no particle.
std::optional<std::size_t> particles_start(const std::vector<Morph>& morphs) {
  std::size_t end = morphs.size();
  while (end > 0 && has_tag(kSymbolTags, morphs.at(end - 1))) {
    --end;
  }
  std::size_t k = end;
  while (k > 0 && is_particle(morphs.at(k - 1))) {
    --k;
  }
  if (k == end) {
    return std::nullopt;
  }
  // A particle fused into the syllable before it ("얘긴" = 얘기 + ㄴ) leaves that syllable whole.
  const auto begin = static_cast<std::size_t>(morphs.at(k).begin);
  const std::size_t after = k > 0 ? static_cast<std::size_t>(morphs.at(k - 1).end) : 0;
  return std::max(begin, after);
}

// Kiwi tags Latin letters SL and digits SN, and analyzes English no further.
bool is_english(const std::vector<Morph>& morphs) {
  const auto latin = [](const Morph& m) { return m.tag == "SL"; };
  return std::ranges::any_of(morphs, latin) && std::ranges::all_of(morphs, [&](const Morph& m) {
           return latin(m) || m.tag == "SN" || has_tag(kSymbolTags, m);
         });
}

// Where an English word's clitic starts, in code points: the apostrophe Kiwi splits off before
// letters ("I'll", "there's"); none without one.
std::optional<std::size_t> clitic_start(const std::vector<Morph>& morphs) {
  for (std::size_t k = 1; k + 1 < morphs.size(); ++k) {
    if (has_tag(kQuoteTags, morphs.at(k)) && morphs.at(k + 1).tag == "SL") {
      return static_cast<std::size_t>(morphs.at(k).begin);
    }
  }
  return std::nullopt;
}

// `utf8` from code point `first` on.
std::string from_code_point(const std::string& utf8, std::size_t first) {
  std::size_t seen = 0;
  for (std::size_t i = 0; i < utf8.size(); ++i) {
    if ((static_cast<unsigned char>(utf8.at(i)) & kContinuationMask) != kContinuationTag &&
        seen++ == first) {
      return utf8.substr(i);
    }
  }
  return {};
}

// A heard word normalized in its sentence, with the particles Kiwi found at its end, or an English
// clitic, cut off and an English number word written in digits. The particles are normalized on
// their own and cut when the word ends with them: normalize() rewrites numbers across words
// ("두 번이" -> "2", "회이") but leaves a particle as it was.
struct Analyzed {
  std::u32string stem;
  bool tagged = false;
  bool cut = false;
  bool english = false;
};

Analyzed analyze(const Word& word, std::u32string norm) {
  if (word.morphs.empty()) {
    return {.stem = std::move(norm), .tagged = false, .cut = false, .english = false};
  }
  const bool english = is_english(word.morphs);
  bool cut = false;
  if (const std::optional<std::size_t> start =
          english ? clitic_start(word.morphs) : particles_start(word.morphs)) {
    const std::u32string tail = normalize(std::array{from_code_point(word.text, *start)}).chars;
    if (norm.ends_with(tail)) {
      norm.resize(norm.size() - tail.size());
      cut = true;
    }
  }
  if (english) {
    const auto* number =
        std::ranges::find(kEnglishNumbers, std::u32string_view(norm),
                          &std::pair<std::u32string_view, std::u32string_view>::first);
    if (number != kEnglishNumbers.end()) {
      norm = number->second;
    }
  }
  return {.stem = std::move(norm), .tagged = true, .cut = cut, .english = english};
}

bool is_counter(const Analyzed& word) { return word.tagged && contains(kCounters, word.stem); }

bool is_predicate(const Analyzed& word) {
  // A particle Kiwi found marks a noun, even one ending like "-서" ("지도에서").
  return !word.cut && ends_with_any(word.stem, kPredicateEndings) &&
         !contains(kPredicateLookalikes, word.stem) &&
         !final_consonant_rules_out_predicate(word.stem);
}

std::u32string term_of(const Analyzed& word) {
  if (!word.tagged || is_predicate(word) || word.stem.size() < kMinTermChars ||
      contains(kStopwords, word.stem) || (word.english && contains(kEnglishStopwords, word.stem))) {
    return {};
  }
  return word.stem;
}

}  // namespace

std::vector<Term> content_terms(std::span<const Word> heard) {
  std::vector<std::string> texts;
  texts.reserve(heard.size());
  for (const Word& w : heard) {
    texts.push_back(w.text);
  }
  const NormText norm = normalize(texts);
  std::vector<std::u32string> normalized(heard.size());
  for (std::size_t k = 0; k < norm.chars.size(); ++k) {
    normalized.at(norm.src.at(k)) += norm.chars.at(k);
  }
  std::vector<Analyzed> words;
  words.reserve(heard.size());
  for (std::size_t i = 0; i < heard.size(); ++i) {
    words.push_back(analyze(heard.subspan(i).front(), std::move(normalized.at(i))));
  }
  std::vector<Term> terms;
  for (std::size_t i = 0; i < words.size(); ++i) {
    const std::size_t first = i;
    std::u32string term;
    if (!has_digit(words.at(i).stem)) {
      term = term_of(words.at(i));
    } else if (words.at(i).tagged) {
      term = words.at(i).stem;
      // A numeral and its counter spoken as two words ("두 번" -> "2", "회") form one term.
      if (is_number(term) && i + 1 < words.size() && is_counter(words.at(i + 1))) {
        term += words.at(++i).stem;
      }
    }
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
