#include "democue/compare/align.h"

#include <gtest/gtest.h>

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
#include "heard.h"

namespace democue::compare {
namespace {

constexpr std::int64_t kWordMs = 400;

// A final utterance whose words are kWordMs apart from t_start_ms.
Utterance utterance(std::int64_t t_start_ms, std::string_view text) {
  Utterance u;
  u.t_start_ms = t_start_ms;
  u.text = text;
  std::int64_t t = t_start_ms;
  for (const std::string& word : split_words(text)) {
    u.words.push_back(
        {.text = word, .t_start_ms = t, .t_end_ms = t + kWordMs, .prob = 1, .morphs = {}});
    t += kWordMs;
  }
  u.t_end_ms = t;
  u.final = FinalInfo{};
  return u;
}

ScriptAlignment align(std::string_view script, std::span<const Utterance> finals,
                      const AlignThresholds& thresholds = kComparisonThresholds) {
  return align_script(script, finals, thresholds);
}

ScriptAlignment align(std::string_view script, std::string_view heard,
                      const AlignThresholds& thresholds = kComparisonThresholds) {
  const std::vector<Utterance> finals{utterance(0, heard)};
  return align_script(script, finals, thresholds);
}

// eval/synthetic/asr/sentences.tsv notation, both sides normalized so whisper's punctuation and
// number spelling ("21km예요.") compare equal to the spoken form ("21킬로미터예요").
std::string label(std::string_view kind, std::string_view intended, std::string_view heard) {
  std::string out(kind);
  out += ':' + normalize_text(intended);
  if (!intended.empty() && !heard.empty()) {
    out += '>';
  }
  return out + normalize_text(heard);
}

std::vector<std::string> differences(const ScriptAlignment& a) {
  std::vector<std::string> out;
  for (const WordDiff& d : a.diffs) {
    if (d.kind == DiffKind::kSubstituted) {
      out.push_back(label("substituted", d.intended, d.heard));
    } else if (d.kind == DiffKind::kMissing) {
      out.push_back(label("missing", d.intended, ""));
    } else if (d.kind == DiffKind::kInserted) {
      out.push_back(label("inserted", "", d.heard));
    }
  }
  return out;
}

struct EvalRow {
  const char* script;
  const char* whisper;  // whisper large-v3-turbo transcript of the spoken column
  std::vector<std::string> expected;
};

// eval/synthetic/asr/sentences.tsv scripts against what whisper wrote for the spoken column.
TEST(AlignScriptTest, EvalSentencesGiveExactlyTheExpectedDiffs) {
  const std::vector<EvalRow> rows{
      {
          .script = "급가속이 2회 감지됐어요.",
          .whisper = "극가속이 두 번 감지됐어요.",
          .expected = {},
      },
      {.script = "배터리는 78% 남았어요.", .whisper = "배터리는 78% 남았어요.", .expected = {}},
      {
          .script = "첫 주문에서 3,000원을 할인해 드려요.",
          .whisper = "첫 주문에서 3,000원을 할인해 드려요.",
          .expected = {},
      },
      {
          .script = "오후 3시 12분에 출발해요.",
          .whisper = "오후 3시 12분에 출발해요.",
          .expected = {},
      },
      {
          .script = "포롱이 자주 가는 목적지를 먼저 추천해 줘요.",
          .whisper = "포롱이 자주 가는 목적지를 나중에 추천해줘요.",
          .expected = {label("substituted", "먼저", "나중에")},
      },
      {
          .script = "가까운 쉼터를 찾아서 잠깐 쉬어 가자고 제안해요.",
          .whisper = "쉼터를 찾아서 쉬어가자고 제안해요.",
          .expected = {label("missing", "가까운", ""), label("missing", "잠깐", "")},
      },
      {
          .script = "운전 점수를 카드로 정리해요.",
          .whisper = "오늘 운전 점수를 카드로 깔끔하게 정리해요.",
          .expected = {label("inserted", "", "오늘"), label("inserted", "", "깔끔하게")},
      },
      {
          .script = "급가속이 2회 감지됐어요.",
          .whisper = "급가속이 3번 감지됐어요.",
          .expected = {label("substituted", "2회", "3번")},
      },
      {
          .script = "남은 거리는 12킬로미터예요.",
          .whisper = "남은 거리는 21km예요.",
          .expected = {label("substituted", "12킬로미터예요", "21킬로미터예요")},
      },
      {
          .script = "설정 창에서 화면 밝기를 바꿀 수 있어요.",
          .whisper = "설정 창에서 화면 밝기를 바꿀 수 있어요.",
          .expected = {},
      },
  };
  for (const EvalRow& row : rows) {
    EXPECT_EQ(differences(align(row.script, row.whisper)), row.expected) << row.script;
  }
}

TEST(AlignScriptTest, SpacingOnlyDifferenceIsNoDiff) {
  EXPECT_TRUE(differences(align("추천해 줘요 받아 보세요", "추천해줘요 받아보세요")).empty());
  EXPECT_TRUE(differences(align("추천해줘요", "추천 해 줘 요")).empty());
}

TEST(AlignScriptTest, SubstitutionCarriesBothSurfacesAndTheHeardTime) {
  const ScriptAlignment a = align("목적지를 먼저 추천해 줘요", "목적지를 나중에 추천해줘요");
  ASSERT_EQ(a.diffs.size(), 4U);
  const WordDiff& d = a.diffs.at(1);
  EXPECT_EQ(d.kind, DiffKind::kSubstituted);
  EXPECT_EQ(d.intended, "먼저");
  EXPECT_EQ(d.heard, "나중에");
  EXPECT_EQ(d.t_ms, kWordMs);
  EXPECT_LT(d.similarity, kComparisonThresholds.word_match_sim);
}

TEST(AlignScriptTest, DeletionIsMissingAtTheHeadInsideAndAtTheTail) {
  const ScriptAlignment a =
      align("가까운 쉼터를 찾아서 잠깐 쉬어 가자고 제안해요", "쉼터를 찾아서 쉬어 가자고");
  EXPECT_EQ(differences(a),
            (std::vector<std::string>{label("missing", "가까운", ""), label("missing", "잠깐", ""),
                                      label("missing", "제안해요", "")}));
  EXPECT_EQ(a.diffs.at(0).t_ms, 0);            // before the first heard word
  EXPECT_EQ(a.diffs.at(3).t_ms, 2 * kWordMs);  // after "찾아서"
}

TEST(AlignScriptTest, InsertionIsFlaggedIncludingALeadingWordOfTheSameUtterance) {
  const ScriptAlignment a =
      align("운전 점수를 카드로 정리해요", "오늘 운전 점수를 카드로 깔끔하게 정리해요");
  ASSERT_FALSE(a.diffs.empty());
  EXPECT_EQ(a.diffs.front().kind, DiffKind::kInserted);
  EXPECT_EQ(a.diffs.front().heard, "오늘");
  EXPECT_EQ(a.diffs.front().t_ms, 0);
  EXPECT_EQ(differences(a), (std::vector<std::string>{label("inserted", "", "오늘"),
                                                      label("inserted", "", "깔끔하게")}));
}

TEST(AlignScriptTest, NeighbouringUtterancesAtEitherEndAreNotInsertions) {
  const std::vector<Utterance> finals{
      utterance(0, "배터리는 78% 남았어요."),
      utterance(5000, "남은 거리는 21km예요."),
      utterance(10000, "설정 창에서 화면 밝기를 바꿀 수 있어요."),
  };
  const ScriptAlignment a = align("남은 거리는 21킬로미터예요.", finals);
  EXPECT_TRUE(differences(a).empty());
  EXPECT_EQ(a.actual_start_ms, 5000);
  EXPECT_EQ(a.actual_end_ms, 5000 + (3 * kWordMs));
}

TEST(AlignScriptTest, UnalignedUtteranceInsideTheScriptIsInserted) {
  const std::vector<Utterance> finals{
      utterance(0, "운전 점수를"),
      utterance(2000, "음"),
      utterance(4000, "카드로 정리해요."),
  };
  EXPECT_EQ(differences(align("운전 점수를 카드로 정리해요.", finals)),
            (std::vector<std::string>{label("inserted", "", "음")}));
}

TEST(AlignScriptTest, SentenceSplitAcrossTwoUtterancesMatches) {
  const std::vector<Utterance> finals{
      utterance(0, "가까운 쉼터를 찾아서"),
      utterance(3000, "잠깐 쉬어 가자고 제안해요."),
  };
  const ScriptAlignment a = align("가까운 쉼터를 찾아서 잠깐 쉬어 가자고 제안해요.", finals);
  EXPECT_TRUE(differences(a).empty());
  EXPECT_EQ(a.actual_start_ms, 0);
  EXPECT_EQ(a.actual_end_ms, 3000 + (4 * kWordMs));
}

TEST(AlignScriptTest, SameValueNumberReadingsMatch) {
  const std::vector<std::pair<const char*, const char*>> pairs{
      {"급가속이 2회 감지됐어요", "급가속이 두 번 감지됐어요"},
      {"3,000원을 할인해 드려요", "삼천 원을 할인해 드려요"},
      {"3,000원을 할인해 드려요", "3천원을 할인해 드려요"},
      {"한 시간 뒤에 도착해요", "1시간 뒤에 도착해요"},
      {"남은 거리는 21킬로미터예요", "남은 거리는 21km예요"},
      {"배터리는 78% 남았어요", "배터리는 칠십팔 퍼센트 남았어요"},
      {"오후 3시 12분에 출발해요", "오후 세 시 십이 분에 출발해요"},
  };
  for (const auto& [script, heard] : pairs) {
    EXPECT_TRUE(differences(align(script, heard, kStrictThresholds)).empty()) << heard;
  }
}

TEST(AlignScriptTest, DifferentNumberValuesAreSubstituted) {
  EXPECT_EQ(differences(align("급가속이 2회 감지됐어요", "급가속이 세 번 감지됐어요")),
            (std::vector<std::string>{label("substituted", "2회", "3번")}));
  EXPECT_EQ(differences(align("남은 거리는 12킬로미터예요", "남은 거리는 21km예요")),
            (std::vector<std::string>{label("substituted", "12킬로미터예요", "21km예요")}));
  EXPECT_EQ(differences(align("2.5초 뒤에 출발해요", "25초 뒤에 출발해요")),
            (std::vector<std::string>{label("substituted", "2.5초", "25초")}));
}

TEST(AlignScriptTest, AsrSpellingSlipsMatchAtTWordButNotWhenStrict) {
  const std::vector<std::pair<const char*, const char*>> slips{
      {"급가속이", "극가속이"},
      {"대시보드에서", "대시포드에서"},
      {"안내돼요", "안내되요"},
  };
  for (const auto& [script, heard] : slips) {
    EXPECT_TRUE(differences(align(script, heard)).empty()) << heard;
    EXPECT_EQ(differences(align(script, heard, kStrictThresholds)),
              (std::vector<std::string>{label("substituted", script, heard)}));
  }
}

// Opposites one jamo apart reach T_word ("급가속이" / "급감속이" 0.91) but say the opposite.
TEST(AlignScriptTest, OppositeWordsAreSubstitutedEvenAboveTWord) {
  const std::vector<std::pair<std::string_view, std::string_view>> opposites{
      {"급가속이", "급감속이"},
      {"화면이켜져요", "화면이꺼져요"},
  };
  for (const auto& [script, heard] : opposites) {
    EXPECT_EQ(differences(align(script, heard)),
              (std::vector<std::string>{label("substituted", script, heard)}))
        << heard;
  }
}

TEST(AlignScriptTest, CountsWerAndCoverage) {
  const ScriptAlignment a =
      align("가까운 쉼터를 찾아서 잠깐 쉬어 가자고", "쉼터를 찾아서 쉬어 가자고 오늘");
  EXPECT_EQ(a.matched, 4);
  EXPECT_EQ(a.missing, 2);
  EXPECT_EQ(a.substituted, 0);
  EXPECT_EQ(a.inserted, 1);
  EXPECT_DOUBLE_EQ(a.wer, 3.0 / 6.0);
  EXPECT_DOUBLE_EQ(a.coverage, 4.0 / 6.0);
}

TEST(AlignScriptTest, EmptyScriptOrHypothesis) {
  const ScriptAlignment no_script = align("", "오늘 운전 점수를");
  EXPECT_TRUE(no_script.diffs.empty());
  EXPECT_DOUBLE_EQ(no_script.wer, 0.0);

  const ScriptAlignment no_heard = align_script("운전 점수를", {}, kComparisonThresholds);
  EXPECT_EQ(differences(no_heard), (std::vector<std::string>{label("missing", "운전", ""),
                                                             label("missing", "점수를", "")}));
  EXPECT_DOUBLE_EQ(no_heard.wer, 1.0);
  EXPECT_DOUBLE_EQ(no_heard.coverage, 0.0);
  EXPECT_FALSE(no_heard.actual_start_ms.has_value());
}

constexpr std::int64_t kIntentId = 7;

NarrationIntent intent(std::int64_t t_start_ms, std::int64_t t_end_ms, std::string_view text) {
  return {
      .intent_id = kIntentId,
      .text = std::string(text),
      .t_start_ms = t_start_ms,
      .t_end_ms = t_end_ms,
  };
}

Utterance final_at(std::int64_t id, std::int64_t t_start_ms, std::string_view text) {
  Utterance u = utterance(t_start_ms, text);
  u.utterance_id = id;
  return u;
}

TEST(IntentAlignmentTest, WindowIsOverlapOrAStartFromTwoSecondsBeforeToFiveSecondsAfter) {
  const NarrationIntent i = intent(10'000, 12'000, "운전 점수를");
  EXPECT_TRUE(in_comparison_window(
      i, final_at(0, 7'000, "아주 긴 문장이 이어져서 결국 의도와 서로 겹쳐요")));
  EXPECT_FALSE(in_comparison_window(i, final_at(0, 7'000, "짧은 말")));
  EXPECT_TRUE(in_comparison_window(i, final_at(0, 8'000, "짧은 말")));
  EXPECT_TRUE(in_comparison_window(i, final_at(0, 17'000, "늦은 말")));
  EXPECT_FALSE(in_comparison_window(i, final_at(0, 17'001, "늦은 말")));
}

TEST(IntentAlignmentTest, AlignsOnlyTheFinalsInTheWindowAndMeasuresTheDelay) {
  const std::vector<Utterance> finals{
      final_at(3, 1'000, "운전 점수를"), final_at(4, 10'500, "오늘 운전 점수를"),
      final_at(5, 12'000, "카드로"),     final_at(6, 13'000, "다음 문장이에요"),
      final_at(7, 30'000, "카드로"),
  };
  const IntentAlignment a = align_intent(intent(10'000, 12'000, "운전 점수를 카드로"), finals);
  EXPECT_EQ(a.intent_id, kIntentId);
  EXPECT_EQ(a.utterance_ids, (std::vector<std::int64_t>{4, 5, 6}));
  EXPECT_EQ(differences(a.alignment), std::vector<std::string>{label("inserted", "", "오늘")});
  EXPECT_EQ(a.delay_ms, std::optional<std::int64_t>(10'500 + kWordMs - 10'000));
}

TEST(IntentAlignmentTest, NoFinalInTheWindowLeavesEveryWordMissingAndNoDelay) {
  const std::vector<Utterance> finals{final_at(0, 30'000, "운전 점수를")};
  const IntentAlignment a = align_intent(intent(0, 2'000, "운전 점수를"), finals);
  EXPECT_TRUE(a.utterance_ids.empty());
  EXPECT_EQ(a.alignment.missing, 2);
  EXPECT_FALSE(a.delay_ms.has_value());
}

TEST(IntentAlignmentTest, AnUnspokenIntentIsMissingNotSubstitutedOntoTheNextSentence) {
  const std::vector<Utterance> finals{final_at(0, 36'500, "운전 점수를 카드로 정리해요.")};
  const IntentAlignment a = align_intent(
      intent(30'500, 33'100, "가까운 쉼터를 찾아서 잠깐 쉬어 가자고 제안해요."), finals);
  EXPECT_EQ(a.alignment.missing, 7);
  EXPECT_EQ(a.alignment.substituted, 0);
  EXPECT_TRUE(a.utterance_ids.empty());
  EXPECT_FALSE(a.delay_ms.has_value());
}

// A pause shorter than the VAD silence keeps two scripted sentences in one final; each intent must
// still find its own sentence instead of paying for its neighbour.
TEST(IntentAlignmentTest, TwoScriptedSentencesInOneFinalEachMatch) {
  const std::vector<Utterance> finals{
      final_at(0, 0, "검색창에 목적지를 입력해요. 추천 경로가 바로 나와요."),
  };
  const IntentAlignment first =
      align_intent(intent(0, 1'600, "검색창에 목적지를 입력해요."), finals);
  const IntentAlignment second =
      align_intent(intent(1'200, 2'800, "추천 경로가 바로 나와요."), finals);
  EXPECT_TRUE(differences(first.alignment).empty());
  EXPECT_TRUE(differences(second.alignment).empty());
  EXPECT_EQ(second.alignment.actual_start_ms, 3 * kWordMs);
}

// Whisper drops sentence punctuation in long finals; the sentence endings still split them.
TEST(IntentAlignmentTest, TwoUnpunctuatedSentencesInOneFinalEachMatch) {
  const std::vector<Utterance> finals{
      final_at(0, 0, "검색창에 목적지를 입력해요 추천 경로가 바로 나옵니다"),
  };
  const IntentAlignment first =
      align_intent(intent(0, 1'600, "검색창에 목적지를 입력해요."), finals);
  const IntentAlignment second =
      align_intent(intent(1'200, 2'800, "추천 경로가 바로 나옵니다."), finals);
  EXPECT_TRUE(differences(first.alignment).empty());
  EXPECT_TRUE(differences(second.alignment).empty());
}

// "주요", "필요" and "중요" end in 요 but are nouns: the sentence goes on after them.
TEST(HeardSentencesTest, NounsEndingInYoDoNotEndASentence) {
  const std::vector<Utterance> finals{
      utterance(0, "주요 기능을 소개합니다 필요 없는 중요 알림은 꺼요"),
  };
  std::vector<std::size_t> lengths;
  for (const std::vector<Word>& sentence : heard_sentences(finals)) {
    lengths.push_back(sentence.size());
  }
  EXPECT_EQ(lengths, (std::vector<std::size_t>{3, 5}));
}

TEST(HeardSentencesTest, ForcedCutMidSentenceMergesIntoNextFinal) {
  constexpr std::int64_t kCutMs = 25'000;
  constexpr std::int64_t kSilenceGapMs = 600;
  constexpr std::int64_t kSecondSpanMs = 1'000;
  constexpr std::int64_t kShortSpanMs = 800;
  Utterance first = final_at(0, 0, "주행 중에는 생성과");
  first.t_start_ms = 0;
  first.t_end_ms = kCutMs;
  Utterance second = final_at(1, kCutMs, "편집을 제한합니다.");
  second.t_start_ms = kCutMs;
  second.t_end_ms = kCutMs + kSecondSpanMs;
  Utterance third = final_at(2, second.t_end_ms + kSilenceGapMs, "다음 문장");
  third.t_start_ms = second.t_end_ms + kSilenceGapMs;
  third.t_end_ms = third.t_start_ms + kShortSpanMs;
  Utterance fourth = final_at(3, third.t_end_ms + kSilenceGapMs, "별도 발화");
  fourth.t_start_ms = third.t_end_ms + kSilenceGapMs;
  fourth.t_end_ms = fourth.t_start_ms + kShortSpanMs;

  const std::vector<Utterance> finals{first, second, third, fourth};
  std::vector<std::size_t> lengths;
  for (const std::vector<Word>& sentence : heard_sentences(finals)) {
    lengths.push_back(sentence.size());
  }
  // first + second merge across the 0 ms forced cut (3 + 2 = 5 words); third and fourth stay split.
  EXPECT_EQ(lengths, (std::vector<std::size_t>{5, 2, 2}));
}

// A 25 s forced final (design.md 5.5) holds many sentences; a real slip in one of them is still the
// only difference, and its neighbours stay clean.
TEST(IntentAlignmentTest, SubstitutionInsideAForcedFinalIsFlaggedAndNeighboursMatch) {
  const std::vector<Utterance> finals{
      final_at(0, 0,
               "출발 전에 목적지를 불러와요. 남은 거리는 21km예요. 배터리는 78% 남았어요. "
               "설정 창에서 화면 밝기를 바꿀 수 있어요."),
  };
  const IntentAlignment before =
      align_intent(intent(0, 1'600, "출발 전에 목적지를 불러와요."), finals);
  const IntentAlignment slip =
      align_intent(intent(1'600, 2'800, "남은 거리는 12킬로미터예요."), finals);
  const IntentAlignment after =
      align_intent(intent(2'800, 4'000, "배터리는 78% 남았어요."), finals);
  const IntentAlignment last =
      align_intent(intent(4'000, 6'400, "설정 창에서 화면 밝기를 바꿀 수 있어요."), finals);
  EXPECT_TRUE(differences(before.alignment).empty());
  EXPECT_EQ(differences(slip.alignment),
            (std::vector<std::string>{label("substituted", "12킬로미터예요", "21km예요")}));
  EXPECT_TRUE(differences(after.alignment).empty());
  EXPECT_TRUE(differences(last.alignment).empty());
}

}  // namespace
}  // namespace democue::compare
