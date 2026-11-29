#include "democue/compare/align.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/speech.h"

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
    u.words.push_back({.text = word, .t_start_ms = t, .t_end_ms = t + kWordMs, .prob = 1});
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

}  // namespace
}  // namespace democue::compare
