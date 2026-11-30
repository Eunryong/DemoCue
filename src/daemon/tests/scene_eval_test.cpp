#include "scene_eval.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace democue::dev {
namespace {

constexpr std::int64_t kTolerance = 100;

// A 0.5 s crossfade at 1.0-1.5 s, a cut at 5 s and unlabeled footage at 8-9 s.
SceneLabels labels() {
  constexpr LabeledTransition kFade{.start_ms = 1000, .end_ms = 1500, .cut = false};
  constexpr LabeledTransition kCut{.start_ms = 5000, .end_ms = 5000, .cut = true};
  constexpr TimeRange kUnlabeled{.start_ms = 8000, .end_ms = 9000};
  return {.transitions = {kFade, kCut}, .unlabeled = {kUnlabeled}};
}

TEST(ScoreScenes, DetectionInsideAFadeOrAtACutIsATruePositive) {
  const SceneScore s = score_scenes({1200, 5000}, labels(), kTolerance);
  EXPECT_EQ(s.true_pos, 2U);
  EXPECT_EQ(s.false_pos, 0U);
  EXPECT_EQ(s.false_neg, 0U);
  EXPECT_EQ(s.gradual_found, 1U);
  EXPECT_EQ(s.cut_found, 1U);
}

TEST(ScoreScenes, ToleranceWidensEachLabelOnBothSides) {
  EXPECT_EQ(score_scenes({900, 5100}, labels(), kTolerance).true_pos, 2U);
  EXPECT_EQ(score_scenes({899, 5101}, labels(), kTolerance).true_pos, 0U);
}

TEST(ScoreScenes, SecondDetectionInTheSameTransitionIsAFalsePositive) {
  const SceneScore s = score_scenes({1100, 1400}, labels(), kTolerance);
  EXPECT_EQ(s.true_pos, 1U);
  EXPECT_EQ(s.false_pos, 1U);
  EXPECT_EQ(s.false_neg, 1U);
}

TEST(ScoreScenes, DetectionsInsideUnlabeledRangesAreIgnored) {
  const SceneScore s = score_scenes({3000, 8500}, labels(), kTolerance);
  EXPECT_EQ(s.false_pos, 1U);
  EXPECT_EQ(s.ignored, 1U);
  EXPECT_EQ(s.false_neg, 2U);
}

TEST(ScoreScenes, CountsLabelsByKind) {
  const SceneScore s = score_scenes({}, labels(), kTolerance);
  EXPECT_EQ(s.gradual_total, 1U);
  EXPECT_EQ(s.cut_total, 1U);
  EXPECT_EQ(s.false_neg, 2U);
}

}  // namespace
}  // namespace democue::dev
