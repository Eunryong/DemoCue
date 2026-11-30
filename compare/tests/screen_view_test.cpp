#include "democue/compare/screen_view.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"

namespace democue::compare {
namespace {

constexpr std::int64_t kScene = 57;
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
// D-15: a wide block centred horizontally in the bottom 15% of the frame.
constexpr Box kSubtitleBox{.x = 660, .y = 1000, .w = 600, .h = 40};

ScreenBlock block(std::string text, Box box) {
  return {.text = std::move(text), .confidence = 1, .box = box};
}

ScreenView view(std::vector<ScreenBlock> blocks) {
  return view_screen(kScene, {.image_w = kWidth, .image_h = kHeight, .blocks = std::move(blocks)},
                     kThresholds);
}

std::vector<std::string> texts(const ScreenView& v) {
  std::vector<std::string> out;
  out.reserve(v.blocks.size());
  for (const ViewBlock& b : v.blocks) {
    out.push_back(b.text);
  }
  return out;
}

std::vector<int> lines(const ScreenView& v) {
  std::vector<int> out;
  out.reserve(v.blocks.size());
  for (const ViewBlock& b : v.blocks) {
    out.push_back(b.line_index);
  }
  return out;
}

std::vector<std::size_t> indexes(const ScreenView& v) {
  std::vector<std::size_t> out;
  out.reserve(v.blocks.size());
  for (const ViewBlock& b : v.blocks) {
    out.push_back(b.index);
  }
  return out;
}

// Detection order is not reading order. The 오늘 badge shares the title's line; 급정거 sits 10 px
// lower than 급가속 2회, within half of their 40 px height; 과속 is a row below.
TEST(ScreenViewTest, BlocksReadByLineTopToBottomThenLeftToRight) {
  const ScreenView v = view({
      block("급정거", {.x = 400, .y = 270, .w = 140, .h = 40}),
      block("주행 요약", {.x = 80, .y = 120, .w = 300, .h = 48}),
      block("과속", {.x = 80, .y = 330, .w = 100, .h = 40}),
      block("급가속 2회", {.x = 80, .y = 260, .w = 260, .h = 40}),
      block("오늘", {.x = 500, .y = 124, .w = 100, .h = 40}),
  });
  EXPECT_EQ(texts(v),
            (std::vector<std::string>{"주행 요약", "오늘", "급가속 2회", "급정거", "과속"}));
  EXPECT_EQ(lines(v), (std::vector<int>{0, 0, 1, 1, 2}));
  EXPECT_EQ(indexes(v), (std::vector<std::size_t>{1, 4, 3, 0, 2}));
  EXPECT_EQ(v.full_text, "주행 요약 오늘 급가속 2회 급정거 과속");
  EXPECT_EQ(v.scene_id, kScene);
}

// Centres 20 px apart: within half of the 100 px title, not within half of the 20 px label.
TEST(ScreenViewTest, LinesNeedCentresWithinHalfTheSmallerHeight) {
  const ScreenView v = view({
      block("큰 제목", {.x = 80, .y = 0, .w = 400, .h = 100}),
      block("작은 설명", {.x = 600, .y = 60, .w = 200, .h = 20}),
  });
  EXPECT_EQ(lines(v), (std::vector<int>{0, 1}));
}

TEST(ScreenViewTest, BottomCentredCaptionIsASubtitleAndStillListed) {
  const ScreenView v = view({
      block("도착 화면이에요", kSubtitleBox),
      block("정차 중", {.x = 80, .y = 120, .w = 200, .h = 40}),
  });
  ASSERT_EQ(v.blocks.size(), 2U);
  EXPECT_EQ(v.blocks.at(0).role, Role::kUi);
  EXPECT_EQ(v.blocks.at(1).role, Role::kSubtitle);
  EXPECT_EQ(v.blocks.at(1).index, 0U);
  EXPECT_EQ(v.full_text, "정차 중 도착 화면이에요");
}

TEST(ScreenViewTest, FindingsAreTheScenesConsistencyChecks) {
  const ScreenView v = view({
      block("• 도착", {.x = 459, .y = 186, .w = 59, .h = 24}),
      block("• 주행 중", {.x = 558, .y = 185, .w = 77, .h = 26}),
  });
  ASSERT_EQ(v.findings.size(), 1U);
  EXPECT_EQ(v.findings.at(0).scene_id, kScene);
  EXPECT_TRUE(std::holds_alternative<ExclusiveStates>(v.findings.at(0).what));
}

// report.json screen_top_text order, which stage 5 fixed as detection order.
TEST(ScreenViewTest, TopTextIsUiTextsInDetectionOrderUpToTheLimit) {
  const ScreenView v = view({
      block("아래", {.x = 80, .y = 500, .w = 200, .h = 40}),
      block("자막 한 줄입니다", kSubtitleBox),
      block("위", {.x = 80, .y = 100, .w = 200, .h = 40}),
      block("가운데", {.x = 80, .y = 300, .w = 200, .h = 40}),
  });
  EXPECT_EQ(top_text(v, 2), (std::vector<std::string>{"아래", "위"}));
  EXPECT_EQ(top_text(v, 8), (std::vector<std::string>{"아래", "위", "가운데"}));
}

constexpr Box kLeft{.x = 80, .y = 100, .w = 300, .h = 40};
constexpr Box kRight{.x = 900, .y = 100, .w = 300, .h = 40};
constexpr Box kRightHalfTop{.x = 800, .y = 0, .w = 600, .h = 300};
constexpr Box kBelowBoth{.x = 0, .y = 400, .w = 1400, .h = 300};

TextQuery query(std::string text, TextMatchMode mode) {
  return {
      .text = std::move(text),
      .mode = mode,
      .min_similarity = kDefaultMinSimilarity,
      .region = std::nullopt,
      .include_subtitles = false,
  };
}

TEST(FindTextTest, ContainsAndExactCompareNormalizedText) {
  const ScreenView v = view({block("오늘의 운전", kLeft), block("급가속 2회", kRight)});
  const std::optional<TextMatch> contains = find_text(v, query("급가속", TextMatchMode::kContains));
  ASSERT_TRUE(contains.has_value());
  EXPECT_EQ(contains.value_or(TextMatch{}).block, 1U);
  EXPECT_EQ(contains.value_or(TextMatch{}).text, "급가속 2회");
  EXPECT_EQ(contains.value_or(TextMatch{}).similarity, 1.0);
  EXPECT_EQ(contains.value_or(TextMatch{}).box.x, kRight.x);
  EXPECT_TRUE(find_text(v, query("급가속2회", TextMatchMode::kExact)).has_value());
  EXPECT_FALSE(find_text(v, query("급가속", TextMatchMode::kExact)).has_value());
}

TEST(FindTextTest, RegexSearchesTheOcrText) {
  const ScreenView v = view({block("오늘의 운전", kLeft), block("급가속 2회", kRight)});
  const std::optional<TextMatch> m = find_text(v, query(R"(^급\S+ \d회$)", TextMatchMode::kRegex));
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m.value_or(TextMatch{}).block, 1U);
  EXPECT_FALSE(find_text(v, query(R"(^\d회)", TextMatchMode::kRegex)).has_value());
}

// design.md 7.1: one jamo of the eight in 급가속 differs, similarity 1 - 1/8.
TEST(FindTextTest, FuzzyFindsAOneSyllableOcrError) {
  const ScreenView v = view({block("급가송 2회", kLeft)});
  const std::optional<TextMatch> m = find_text(v, query("급가속", TextMatchMode::kFuzzy));
  ASSERT_TRUE(m.has_value());
  EXPECT_DOUBLE_EQ(m.value_or(TextMatch{}).similarity, 0.875);
  EXPECT_FALSE(find_text(v, query("급가속", TextMatchMode::kContains)).has_value());
  constexpr double kAboveOneJamoInEight = 0.9;
  TextQuery strict = query("급가속", TextMatchMode::kFuzzy);
  strict.min_similarity = kAboveOneJamoInEight;
  EXPECT_FALSE(find_text(v, strict).has_value());
}

TEST(FindTextTest, HighestSimilarityWinsThenReadingOrder) {
  const ScreenView fuzzy = view({block("급가송", kLeft), block("급가속", kRight)});
  EXPECT_EQ(find_text(fuzzy, query("급가속", TextMatchMode::kFuzzy)).value_or(TextMatch{}).block,
            1U);
  // Detection order puts the right block first; reading order puts the left one first.
  const ScreenView tie = view({block("급가속 알림", kRight), block("급가속 2회", kLeft)});
  EXPECT_EQ(find_text(tie, query("급가속", TextMatchMode::kContains)).value_or(TextMatch{}).block,
            1U);
}

TEST(FindTextTest, RegionKeepsBlocksCentredInsideIt) {
  const ScreenView v = view({block("급가속 2회", kLeft), block("급가속 2회", kRight)});
  TextQuery q = query("급가속", TextMatchMode::kContains);
  q.region = kRightHalfTop;
  EXPECT_EQ(find_text(v, q).value_or(TextMatch{}).block, 1U);
  q.region = kBelowBoth;
  EXPECT_FALSE(find_text(v, q).has_value());
}

TEST(FindTextTest, SubtitlesAreSearchedOnlyWhenAsked) {
  const ScreenView v = view({block("도착 화면이에요", kSubtitleBox)});
  TextQuery q = query("도착", TextMatchMode::kContains);
  EXPECT_FALSE(find_text(v, q).has_value());
  q.include_subtitles = true;
  EXPECT_EQ(find_text(v, q).value_or(TextMatch{}).text, "도착 화면이에요");
}

}  // namespace
}  // namespace democue::compare
