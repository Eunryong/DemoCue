#include "asr_eval.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "democue/audio_ring.h"
#include "democue/speech.h"

namespace democue::dev {
namespace {

TEST(DiffLabelTest, NormalizesBothSidesSoNumberSpellingsMeet) {
  EXPECT_EQ(diff_label("substituted", "12킬로미터예요.", "21km예요."),
            "substituted:12킬로미터예요>21킬로미터예요");
  EXPECT_EQ(diff_label("missing", "가까운", ""), "missing:가까운");
  EXPECT_EQ(diff_label("inserted", "", "오늘"), "inserted:오늘");
}

TEST(DiffLabelTest, ExpectedCellsParseToTheSameLabels) {
  EXPECT_TRUE(expected_labels("-").empty());
  EXPECT_EQ(expected_labels("substituted:2회>3번"),
            std::vector<std::string>{diff_label("substituted", "2회", "세 번")});
  EXPECT_EQ(expected_labels("missing:가까운 missing:잠깐"),
            (std::vector<std::string>{"missing:가까운", "missing:잠깐"}));
  EXPECT_EQ(expected_labels("inserted:오늘"), std::vector<std::string>{"inserted:오늘"});
}

TEST(ScoreDiffsTest, EachLabelMatchesAtMostOnce) {
  const DiffScore s =
      score_diffs({"missing:가", "missing:가", "inserted:나"}, {"missing:가", "substituted:다>라"});
  EXPECT_EQ(s.true_pos, std::vector<std::string>{"missing:가"});
  EXPECT_EQ(s.false_pos, (std::vector<std::string>{"missing:가", "inserted:나"}));
  EXPECT_EQ(s.false_neg, std::vector<std::string>{"substituted:다>라"});
}

TEST(ExactStatsTest, NearestRankPercentiles) {
  constexpr std::int64_t kCount = 20;
  constexpr std::int64_t kStep = 100;
  std::vector<std::int64_t> values;
  for (std::int64_t v = kCount; v >= 1; --v) {
    values.push_back(v * kStep);
  }
  const ExactStats s = exact_stats(values);
  EXPECT_EQ(s.p50, 10 * kStep);
  EXPECT_EQ(s.p95, 19 * kStep);
  EXPECT_EQ(s.max, kCount * kStep);
  EXPECT_EQ(s.count, static_cast<std::size_t>(kCount));
  EXPECT_EQ(exact_stats({}).count, 0U);
}

constexpr float kVoice = 0.1F;  // -20 dBFS
constexpr std::int64_t kClipMs = 1200;
constexpr std::int64_t kOnsetMs = 100;
constexpr std::int64_t kPauseStartMs = 400;
constexpr std::int64_t kPauseEndMs = 600;
constexpr std::int64_t kOffsetMs = 900;

// Voiced from the onset to the pause and from the pause to the offset, silent elsewhere.
std::vector<float> two_phrases() {
  std::vector<float> pcm(static_cast<std::size_t>(kClipMs * kSamplesPerMs), 0);
  const std::vector<Pause> voiced_runs{
      {.start_ms = kOnsetMs, .end_ms = kPauseStartMs},
      {.start_ms = kPauseEndMs, .end_ms = kOffsetMs},
  };
  for (const Pause& voiced : voiced_runs) {
    for (std::int64_t s = voiced.start_ms * kSamplesPerMs; s < voiced.end_ms * kSamplesPerMs; ++s) {
      pcm.at(static_cast<std::size_t>(s)) = (s % 2 == 0) ? kVoice : -kVoice;
    }
  }
  return pcm;
}

TEST(FindAnchorsTest, FindsOnsetOffsetAndPausesInsideTheWindow) {
  const auto whole = find_anchors(two_phrases(), 0, kClipMs);
  ASSERT_TRUE(whole.has_value());
  const SpeechAnchors a = whole.value_or(SpeechAnchors{});
  EXPECT_EQ(a.onset_ms, kOnsetMs);
  EXPECT_EQ(a.offset_ms, kOffsetMs);
  ASSERT_EQ(a.pauses.size(), 1U);
  EXPECT_EQ(a.pauses.at(0).start_ms, kPauseStartMs);
  EXPECT_EQ(a.pauses.at(0).end_ms, kPauseEndMs);

  const auto second = find_anchors(two_phrases(), kPauseEndMs - kOnsetMs, kClipMs);
  EXPECT_EQ(second.value_or(SpeechAnchors{}).onset_ms, kPauseEndMs);
  EXPECT_FALSE(find_anchors(two_phrases(), kOffsetMs + kOnsetMs, kClipMs).has_value());
}

TEST(EdgeErrorsTest, PairsCommaWordsWithPausesOnlyWhenTheyMatchOneToOne) {
  constexpr std::int64_t kEarly = 20;
  constexpr std::int64_t kLate = 50;
  const std::vector<Word> words{
      {.text = "길벗과", .t_start_ms = kOnsetMs + kEarly, .t_end_ms = 250, .prob = 1, .morphs = {}},
      {
          .text = "포롱,",
          .t_start_ms = 250,
          .t_end_ms = kPauseStartMs - kEarly,
          .prob = 1,
          .morphs = {},
      },
      {
          .text = "오늘도",
          .t_start_ms = kPauseEndMs + kLate,
          .t_end_ms = kOffsetMs + kLate,
          .prob = 1,
          .morphs = {},
      },
  };
  SpeechAnchors anchors{.onset_ms = kOnsetMs, .offset_ms = kOffsetMs, .pauses = {}};
  EdgeErrors unpaired;
  add_edge_errors(anchors, words, unpaired);
  EXPECT_TRUE(unpaired.pause.empty());
  EXPECT_EQ(unpaired.onset, std::vector<std::int64_t>{kEarly});
  EXPECT_EQ(unpaired.offset, std::vector<std::int64_t>{kLate});

  anchors.pauses.push_back({.start_ms = kPauseStartMs, .end_ms = kPauseEndMs});
  EdgeErrors e;
  add_edge_errors(anchors, words, e);
  EXPECT_EQ(e.pause, (std::vector<std::int64_t>{-kEarly, kLate}));
}

}  // namespace
}  // namespace democue::dev
