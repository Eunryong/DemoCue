#include "consistency.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "screen.h"

namespace democue::compare {
namespace {

constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
constexpr std::int64_t kScene = 7;

ScreenBlock block(std::string text, Box box, float confidence = 1) {
  return {.text = std::move(text), .confidence = confidence, .box = box};
}

std::vector<ConsistencyFinding> check(std::vector<ScreenBlock> blocks) {
  const OcrResult ocr{.image_w = kWidth, .image_h = kHeight, .blocks = std::move(blocks)};
  return check_consistency(read_screen(kScene, ocr), kThresholds);
}

std::vector<std::size_t> evidence_blocks(const ConsistencyFinding& finding) {
  std::vector<std::size_t> out;
  out.reserve(finding.evidence.size());
  for (const Evidence& e : finding.evidence) {
    out.push_back(e.block);
  }
  return out;
}

TEST(ConsistencyTest, SameLabelWithTwoValues) {
  const float bottom_confidence = 0.8F;
  const std::vector<ScreenBlock> blocks{
      block("총 4건", {.x = 1500, .y = 700, .w = 80, .h = 24}, bottom_confidence),
      block("총 3건", {.x = 100, .y = 150, .w = 80, .h = 24}),
  };

  const auto findings = check(blocks);
  ASSERT_EQ(findings.size(), 1U);
  const auto* mismatch = std::get_if<ValueMismatch>(&findings.at(0).what);
  ASSERT_NE(mismatch, nullptr);
  EXPECT_EQ(mismatch->label, "총");
  EXPECT_EQ(mismatch->unit, "건");
  EXPECT_DOUBLE_EQ(mismatch->first, 3);  // the upper place
  EXPECT_DOUBLE_EQ(mismatch->second, 4);
  EXPECT_DOUBLE_EQ(findings.at(0).confidence, bottom_confidence);
  EXPECT_EQ(evidence_blocks(findings.at(0)), (std::vector<std::size_t>{1, 0}));
}

// Car E4 shot 06: the trip card and the next-turn card disagree on the remaining distance. One
// value is a "·"-joined part of a line, the other sits in a block right of its label.
TEST(ConsistencyTest, DecimalValuesAcrossSeparatorsAndRows) {
  const std::vector<ScreenBlock> blocks{
      block("서울숲 가는 길·남은 거리 8.7 km", {.x = 97, .y = 725, .w = 298, .h = 22}),
      block("남은 거리", {.x = 1362, .y = 638, .w = 80, .h = 19}),
      block("7.8km", {.x = 1460, .y = 638, .w = 50, .h = 19}),
  };

  const auto findings = check(blocks);
  ASSERT_EQ(findings.size(), 1U);
  const auto* mismatch = std::get_if<ValueMismatch>(&findings.at(0).what);
  ASSERT_NE(mismatch, nullptr);
  EXPECT_EQ(mismatch->label, "남은거리");
  EXPECT_DOUBLE_EQ(mismatch->first, 7.8);
  EXPECT_DOUBLE_EQ(mismatch->second, 8.7);
}

TEST(ConsistencyTest, LabelSeenThreeTimesIsARowAttribute) {
  const std::vector<ScreenBlock> blocks{
      block("총 3건", {.x = 100, .y = 150, .w = 80, .h = 24}),
      block("총 4건", {.x = 700, .y = 400, .w = 80, .h = 24}),
      block("총 5건", {.x = 1500, .y = 700, .w = 80, .h = 24}),
  };
  EXPECT_TRUE(check(blocks).empty());
}

TEST(ConsistencyTest, ApproximateValuesNeverDisagree) {
  const std::vector<ScreenBlock> blocks{
      block("약 12분", {.x = 1682, .y = 460, .w = 90, .h = 34}),
      block("약 9분", {.x = 1691, .y = 577, .w = 82, .h = 35}),
  };
  EXPECT_TRUE(check(blocks).empty());
}

TEST(ConsistencyTest, ExclusiveStateBadges) {
  const std::vector<ScreenBlock> blocks{
      block("• 도착", {.x = 459, .y = 186, .w = 59, .h = 24}),
      block("• 주행 중", {.x = 558, .y = 185, .w = 77, .h = 26}),
      block("서울숲 도착", {.x = 447, .y = 245, .w = 266, .h = 54}),
  };

  const auto findings = check(blocks);
  ASSERT_EQ(findings.size(), 1U);
  const auto* states = std::get_if<ExclusiveStates>(&findings.at(0).what);
  ASSERT_NE(states, nullptr);
  EXPECT_EQ(states->first, "도착");
  EXPECT_EQ(states->second, "주행중");
  EXPECT_EQ(evidence_blocks(findings.at(0)), (std::vector<std::size_t>{0, 1}));
}

TEST(ConsistencyTest, StatesInsideSentencesOrLabelsAreSilent) {
  const std::vector<ScreenBlock> blocks{
      block("주행 중에는 도착 시간만 보여 줘요", {.x = 100, .y = 300, .w = 400, .h = 20}),
      block("• 주행 중", {.x = 558, .y = 185, .w = 77, .h = 26}),
      block("도착 예정", {.x = 1515, .y = 398, .w = 70, .h = 22}),
  };
  EXPECT_TRUE(check(blocks).empty());
}

TEST(ConsistencyTest, ArrivedAndParkedAgree) {
  const std::vector<ScreenBlock> blocks{
      block("• 도착", {.x = 459, .y = 186, .w = 59, .h = 24}),
      block("• 주차 완료", {.x = 558, .y = 188, .w = 92, .h = 21}),
  };
  EXPECT_TRUE(check(blocks).empty());
}

}  // namespace
}  // namespace democue::compare
