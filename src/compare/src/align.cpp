#include "democue/compare/align.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/shared/report_names.h"
#include "democue/speech.h"
#include "hangul.h"
#include "heard.h"
#include "jamo.h"

namespace democue::compare {
namespace {

// Costs are in thirds of an edit so a syllable substitution can cost one per differing jamo
// (onset, nucleus, coda) and stay integral; an insertion or deletion is a whole edit.
constexpr int kIndelCost = 3;

using Owner = std::optional<std::uint32_t>;

// The heard stream: every word of the finals in time order and the heard sentence it belongs to.
// A final can hold several sentences (a pause shorter than the VAD silence, or a forced cut), so a
// sentence also ends inside a final, at a sentence end word.
struct Heard {
  std::vector<std::string> texts;
  std::vector<const Word*> words;
  std::vector<std::size_t> sentence;
};

// Whisper ends most sentences with . ? or !, but drops them in long finals (demo2's 25 s forced
// finals). Narration is polite or formal speech, whose sentences end in one of these endings.
constexpr std::array<std::string_view, 3> kSentenceEndings{"니다", "요", "까"};
// Sino-Korean nouns that end in 요 and stand as their own word ("주요 기능", "필요 없는"); with a
// particle or 하다 after them ("필요해요") the word ends elsewhere or really ends the sentence.
constexpr std::array<std::string_view, 6> kNounsEndingInYo{
    "주요", "필요", "중요", "불필요", "개요", "수요",
};

bool ends_sentence(std::string_view word) {
  if (!word.empty() && std::string_view(".?!").find(word.back()) != std::string_view::npos) {
    return true;
  }
  if (std::ranges::find(kNounsEndingInYo, word) != kNounsEndingInYo.end()) {
    return false;
  }
  return std::ranges::any_of(kSentenceEndings,
                             [&](std::string_view ending) { return word.ends_with(ending); });
}

// SpeechSegmenter cuts a continuous utterance at kMaxUtteranceSamples (25 s) with zero silence
// gap (next.t_start_ms == prev.t_end_ms), which can split a sentence mid-clause. Keep the sentence
// open across such a forced cut when the previous final did not end on a sentence boundary.
constexpr std::int64_t kForcedCutGapMs = 50;

bool continues_after_forced_cut(std::span<const Utterance> finals, std::size_t index) {
  if (index + 1 >= finals.size()) {
    return false;
  }
  const Utterance& current = finals.subspan(index).front();
  const Utterance& next = finals.subspan(index + 1).front();
  if (current.t_end_ms <= current.t_start_ms || next.words.empty()) {
    return false;
  }
  const std::int64_t gap_ms = next.t_start_ms - current.t_end_ms;
  return gap_ms >= 0 && gap_ms <= kForcedCutGapMs;
}

Heard flatten(std::span<const Utterance> finals) {
  Heard heard;
  std::size_t sentence = 0;
  for (std::size_t i = 0; i < finals.size(); ++i) {
    const Utterance& utterance = finals.subspan(i).front();
    for (const Word& w : utterance.words) {
      heard.texts.push_back(w.text);
      heard.words.push_back(&w);
      heard.sentence.push_back(sentence);
      sentence += ends_sentence(w.text) ? 1 : 0;
    }
    if (!utterance.words.empty() && !ends_sentence(utterance.words.back().text) &&
        !continues_after_forced_cut(finals, i)) {
      ++sentence;
    }
  }
  return heard;
}

// Digits and Latin letters never partially match: "12" and "21" are different numbers.
int substitution_cost(char32_t a, char32_t b) {
  if (a == b) {
    return 0;
  }
  if (!is_syllable(a) || !is_syllable(b)) {
    return kIndelCost;
  }
  const Jamo x = decompose(a);
  const Jamo y = decompose(b);
  return static_cast<int>(x.lead != y.lead) + static_cast<int>(x.vowel != y.vowel) +
         static_cast<int>(x.tail != y.tail);
}

enum class Step : std::uint8_t { kDiagonal, kDelete, kInsert };

// Ties prefer the diagonal, so equal-cost alignments pair chars instead of splitting them.
Step cheapest(int diagonal, int deletion, int insertion) {
  if (diagonal <= deletion && diagonal <= insertion) {
    return Step::kDiagonal;
  }
  return deletion <= insertion ? Step::kDelete : Step::kInsert;
}

// Edit-distance alignment, global over the script and fitting over the heard stream: heard
// sentences before and after the script cost nothing, so neighbouring sentences in the window are
// skipped. Plain local alignment (design.md 7.2 wording) would also drop a missing script head or
// tail. The heard stream may only be cut at sentence boundaries (cuts[j]: before heard char j);
// cutting at any word lets the script end early on a cheap substitution ("정리해요" against
// "깔끔하게") and leave the real match in the free tail. Returns, per heard char, the script char
// it is aligned with.
std::vector<std::optional<std::size_t>> align_chars(std::u32string_view script,
                                                    std::u32string_view heard,
                                                    const std::vector<bool>& cuts) {
  const std::size_t n = script.size();
  const std::size_t m = heard.size();
  const std::size_t width = m + 1;
  std::vector<int> cost((n + 1) * width, 0);
  std::vector<Step> step((n + 1) * width, Step::kInsert);
  for (std::size_t j = 1; j <= m; ++j) {
    cost.at(j) = cuts.at(j) ? 0 : cost.at(j - 1) + kIndelCost;
  }
  for (std::size_t i = 1; i <= n; ++i) {
    cost.at(i * width) = static_cast<int>(i) * kIndelCost;
    step.at(i * width) = Step::kDelete;
    for (std::size_t j = 1; j <= m; ++j) {
      const int diagonal =
          cost.at(((i - 1) * width) + j - 1) + substitution_cost(script.at(i - 1), heard.at(j - 1));
      const int deletion = cost.at(((i - 1) * width) + j) + kIndelCost;
      const int insertion = cost.at((i * width) + j - 1) + kIndelCost;
      cost.at((i * width) + j) = std::min({diagonal, deletion, insertion});
      step.at((i * width) + j) = cheapest(diagonal, deletion, insertion);
    }
  }
  std::size_t j = 0;
  for (std::size_t end = 1; end <= m; ++end) {
    if (cuts.at(end) && cost.at((n * width) + end) < cost.at((n * width) + j)) {
      j = end;
    }
  }
  std::vector<std::optional<std::size_t>> pair(m);
  for (std::size_t i = n; i > 0;) {
    const Step s = step.at((i * width) + j);
    if (s == Step::kDiagonal) {
      pair.at(j - 1) = i - 1;
    }
    i -= s == Step::kInsert ? 0 : 1;
    j -= s == Step::kDelete ? 0 : 1;
  }
  return pair;
}

// Which script word each heard char belongs to. A heard word that the alignment covers only in
// part ("추천해줘요" against "추천해 줘요", or an extra syllable) still belongs to the script
// words it overlaps: its unaligned chars take the owner of the nearest aligned char in that word.
std::vector<Owner> heard_owners(const NormText& script, const NormText& heard, const Heard& words) {
  std::vector<bool> cuts(heard.chars.size() + 1, true);
  for (std::size_t k = 1; k < heard.chars.size(); ++k) {
    cuts.at(k) = words.sentence.at(heard.src.at(k - 1)) != words.sentence.at(heard.src.at(k));
  }
  const std::vector<std::optional<std::size_t>> pair = align_chars(script.chars, heard.chars, cuts);
  std::vector<Owner> owner(pair.size());
  for (std::size_t k = 0; k < pair.size(); ++k) {
    if (const std::optional<std::size_t> p = pair.at(k)) {
      owner.at(k) = script.src.at(*p);
    }
  }
  for (std::size_t k = 1; k < owner.size(); ++k) {
    if (!owner.at(k) && heard.src.at(k) == heard.src.at(k - 1)) {
      owner.at(k) = owner.at(k - 1);
    }
  }
  for (std::size_t k = owner.size(); k-- > 1;) {
    if (!owner.at(k - 1) && heard.src.at(k - 1) == heard.src.at(k)) {
      owner.at(k - 1) = owner.at(k);
    }
  }
  return owner;
}

std::vector<std::u32string> digit_runs(std::u32string_view chars) {
  std::vector<std::u32string> runs;
  bool in_run = false;
  for (const char32_t c : chars) {
    const bool digit = c >= U'0' && c <= U'9';
    if (digit && !in_run) {
      runs.emplace_back();
    }
    if (digit) {
      runs.back() += c;
    }
    in_run = digit;
  }
  return runs;
}

// The heard side of one script word.
struct Span {
  std::u32string chars;
  std::vector<std::uint32_t> words;  // heard word indices, in order
  std::optional<std::size_t> first_char;
};

struct Layout {
  std::vector<Span> spans;    // per script word
  std::vector<bool> aligned;  // per heard word: owns at least one aligned char
};

Layout make_layout(const NormText& script, const NormText& heard, std::size_t script_words,
                   const Heard& words) {
  const std::vector<Owner> owner = heard_owners(script, heard, words);
  Layout out{
      .spans = std::vector<Span>(script_words),
      .aligned = std::vector<bool>(words.texts.size()),
  };
  for (std::size_t k = 0; k < owner.size(); ++k) {
    const Owner o = owner.at(k);
    if (!o) {
      continue;
    }
    Span& span = out.spans.at(*o);
    const std::uint32_t h = heard.src.at(k);
    span.chars += heard.chars.at(k);
    if (span.words.empty() || span.words.back() != h) {
      span.words.push_back(h);
    }
    span.first_char = span.first_char.value_or(k);
    out.aligned.at(h) = true;
  }
  return out;
}

struct Inserted {
  std::size_t position;  // first heard char, to order it among the script words
  std::uint32_t word;
};

// Unaligned heard words inside the aligned stretch, or in a heard sentence that has aligned words
// ("오늘" opening the same sentence). Unaligned sentences are neighbours in the window, not
// insertions.
std::vector<Inserted> inserted_words(const NormText& heard_norm, const Heard& heard,
                                     const std::vector<bool>& aligned) {
  const auto first = std::ranges::find(aligned, true) - aligned.begin();
  const auto last = aligned.rend() - std::ranges::find(aligned.rbegin(), aligned.rend(), true) - 1;
  std::vector<bool> sentence_aligned(heard.sentence.empty() ? 0 : heard.sentence.back() + 1);
  for (std::size_t h = 0; h < aligned.size(); ++h) {
    if (aligned.at(h)) {
      sentence_aligned.at(heard.sentence.at(h)) = true;
    }
  }
  std::vector<Inserted> out;
  for (std::size_t k = 0; k < heard_norm.src.size(); ++k) {
    const std::uint32_t h = heard_norm.src.at(k);
    const auto index = static_cast<std::ptrdiff_t>(h);
    const bool word_start = k == 0 || heard_norm.src.at(k - 1) != h;
    const bool inside = first < index && index < last;
    if (word_start && !aligned.at(h) && (inside || sentence_aligned.at(heard.sentence.at(h)))) {
      out.push_back({.position = k, .word = h});
    }
  }
  return out;
}

std::string join_heard(const Heard& heard, std::span<const std::uint32_t> words) {
  std::string out;
  for (const std::uint32_t h : words) {
    out += out.empty() ? "" : " ";
    out += heard.texts.at(h);
  }
  return out;
}

// Opposites a jamo or two apart, so their similarity reaches T_word ("급가속" / "급감속" 0.91,
// "켜져요" / "꺼져요"), though the narration then says the opposite of the script.
constexpr std::array<std::pair<std::u32string_view, std::u32string_view>, 2> kOpposites{{
    {U"가속", U"감속"},
    {U"켜", U"꺼"},
}};  // NOLINT(readability-trailing-comma): the outer braces are std::array's aggregate member

bool says_the_opposite(std::u32string_view a, std::u32string_view b) {
  return std::ranges::any_of(kOpposites, [&](const auto& pair) {
    const auto has = [](std::u32string_view s, std::u32string_view part) {
      return s.find(part) != std::u32string_view::npos;
    };
    const bool a_first = has(a, pair.first) && !has(a, pair.second);
    const bool a_second = has(a, pair.second) && !has(a, pair.first);
    return (a_first && has(b, pair.second) && !has(b, pair.first)) ||
           (a_second && has(b, pair.first) && !has(b, pair.second));
  });
}

// Digits must agree exactly: "12킬로미터예요" vs "21킬로미터예요" has jamo similarity 0.87.
WordDiff script_row(const std::string& intended, std::u32string_view intended_chars,
                    const Span& span, const Heard& heard, double word_match_sim) {
  if (span.words.empty()) {
    return {
        .kind = DiffKind::kMissing,
        .intended = intended,
        .heard = {},
        .t_ms = 0,
        .similarity = 0,
    };
  }
  const double sim = jamo_similarity(intended_chars, span.chars);
  const bool match = sim >= word_match_sim &&
                     digit_runs(intended_chars) == digit_runs(span.chars) &&
                     !says_the_opposite(intended_chars, span.chars);
  return {
      .kind = match ? DiffKind::kMatch : DiffKind::kSubstituted,
      .intended = intended,
      .heard = join_heard(heard, span.words),
      .t_ms = heard.words.at(span.words.front())->t_start_ms,
      .similarity = static_cast<float>(sim),
  };
}

void count_rows(ScriptAlignment& out) {
  const auto count = [&](DiffKind kind) {
    return static_cast<int>(std::ranges::count(out.diffs, kind, &WordDiff::kind));
  };
  out.matched = count(DiffKind::kMatch);
  out.substituted = count(DiffKind::kSubstituted);
  out.missing = count(DiffKind::kMissing);
  out.inserted = count(DiffKind::kInserted);
  const int words = out.matched + out.substituted + out.missing;
  if (words > 0) {
    out.wer = static_cast<double>(out.substituted + out.missing + out.inserted) / words;
    out.coverage = static_cast<double>(out.matched) / words;
  }
}

}  // namespace

ScriptAlignment align_script(std::string_view script_text, std::span<const Utterance> finals,
                             const AlignThresholds& thresholds) {
  const std::vector<std::string> script_words = split_words(script_text);
  const NormText script = normalize(script_words);
  const Heard heard = flatten(finals);
  const NormText heard_norm = normalize(heard.texts);
  const Layout layout = make_layout(script, heard_norm, script_words.size(), heard);
  const std::vector<Inserted> inserted = inserted_words(heard_norm, heard, layout.aligned);

  std::vector<std::u32string> script_chars(script_words.size());
  for (std::size_t k = 0; k < script.chars.size(); ++k) {
    script_chars.at(script.src.at(k)) += script.chars.at(k);
  }
  ScriptAlignment out;
  const auto first = std::ranges::find(layout.aligned, true);
  if (first != layout.aligned.end()) {
    const auto last = std::ranges::find(layout.aligned.rbegin(), layout.aligned.rend(), true);
    out.actual_start_ms = heard.words.at(first - layout.aligned.begin())->t_start_ms;
    out.actual_end_ms = heard.words.at(layout.aligned.rend() - last - 1)->t_end_ms;
  }
  std::int64_t heard_end_ms = out.actual_start_ms.value_or(0);
  auto next = inserted.begin();
  const auto add_inserted_before = [&](std::size_t position) {
    for (; next != inserted.end() && next->position < position; ++next) {
      const Word& w = *heard.words.at(next->word);
      out.diffs.push_back({
          .kind = DiffKind::kInserted,
          .intended = {},
          .heard = w.text,
          .t_ms = w.t_start_ms,
          .similarity = 0,
      });
      heard_end_ms = w.t_end_ms;
    }
  };
  for (std::size_t w = 0; w < script_words.size(); ++w) {
    if (script_chars.at(w).empty()) {
      continue;  // punctuation only, or digits merged into the previous word ("2만 5천")
    }
    const Span& span = layout.spans.at(w);
    if (span.first_char) {
      add_inserted_before(*span.first_char);
    }
    WordDiff row =
        script_row(script_words.at(w), script_chars.at(w), span, heard, thresholds.word_match_sim);
    if (row.kind == DiffKind::kMissing) {
      row.t_ms = heard_end_ms;
    } else {
      heard_end_ms = heard.words.at(span.words.back())->t_end_ms;
    }
    out.diffs.push_back(std::move(row));
  }
  add_inserted_before(heard_norm.chars.size());
  count_rows(out);
  return out;
}

std::vector<std::vector<Word>> heard_sentences(std::span<const Utterance> finals) {
  const Heard heard = flatten(finals);
  std::vector<std::vector<Word>> out;
  for (std::size_t k = 0; k < heard.words.size(); ++k) {
    if (k == 0 || heard.sentence.at(k) != heard.sentence.at(k - 1)) {
      out.emplace_back();
    }
    out.back().push_back(*heard.words.at(k));
  }
  return out;
}

bool in_comparison_window(const NarrationIntent& intent, const Utterance& final) {
  const bool overlaps = final.t_start_ms <= intent.t_end_ms && final.t_end_ms >= intent.t_start_ms;
  return overlaps || (final.t_start_ms >= intent.t_start_ms - kIntentLeadMs &&
                      final.t_start_ms <= intent.t_end_ms + kIntentLateMs);
}

IntentAlignment align_intent(const NarrationIntent& intent, std::span<const Utterance> finals) {
  std::vector<Utterance> window;
  IntentAlignment out;
  out.intent_id = intent.intent_id;
  for (const Utterance& u : finals) {
    if (in_comparison_window(intent, u)) {
      window.push_back(u);
      out.utterance_ids.push_back(u.utterance_id);
    }
  }
  out.alignment = align_script(intent.text, window, kComparisonThresholds);
  if (out.alignment.matched == 0) {
    // The fitting alignment must place every script word, so an unspoken intent would otherwise
    // be substituted onto the next sentence in its window. With no word matching, nothing in the
    // window is this intent: every word is missing.
    window.clear();
    out.utterance_ids.clear();
    out.alignment = align_script(intent.text, window, kComparisonThresholds);
  }
  if (out.alignment.actual_start_ms) {
    out.delay_ms = *out.alignment.actual_start_ms - intent.t_start_ms;
  }
  return out;
}

}  // namespace democue::compare
