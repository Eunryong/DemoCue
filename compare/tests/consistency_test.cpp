#include "consistency.h"

#include <gtest/gtest.h>

#include <algorithm>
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

// The event list of car E4 shot 01: a time column at x 696, the event type at x 845, rows 81 px
// apart.
constexpr Box kTimeCell{.x = 696, .y = 0, .w = 91, .h = 23};
constexpr Box kEventCell{.x = 845, .y = -1, .w = 61, .h = 26};
constexpr int kRowPitch = 81;
constexpr int kFirstRow = 313;

// Summary blocks of the same screen, left of the list.
constexpr Box kSummaryBox{.x = 114, .y = 608, .w = 83, .h = 23};
constexpr Box kSecondSummaryBox{.x = 239, .y = 608, .w = 82, .h = 23};

ScreenBlock block(std::string text, Box box, float confidence = 1) {
  return {.text = std::move(text), .confidence = confidence, .box = box};
}

Box at_row(Box cell, int y) {
  cell.y += y;
  return cell;
}

void add_event_list(std::vector<ScreenBlock>& blocks, const std::vector<std::string>& events,
                    int top = kFirstRow) {
  int y = top;
  for (const std::string& name : events) {
    blocks.push_back(block("오후03:03", at_row(kTimeCell, y)));
    blocks.push_back(block(name, at_row(kEventCell, y)));
    y += kRowPitch;
  }
}

// count_mismatch is off by default (compare-stage5.md); these tests check the rule itself.
constexpr Thresholds kWithCountMismatch = [] {
  Thresholds t = kThresholds;
  t.count_mismatch = true;
  return t;
}();

std::vector<ConsistencyFinding> check(std::vector<ScreenBlock> blocks,
                                      const Thresholds& thresholds = kWithCountMismatch) {
  const OcrResult ocr{.image_w = kWidth, .image_h = kHeight, .blocks = std::move(blocks)};
  return check_consistency(read_screen(kScene, ocr), thresholds);
}

std::vector<std::size_t> evidence_blocks(const ConsistencyFinding& finding) {
  std::vector<std::size_t> out;
  out.reserve(finding.evidence.size());
  for (const Evidence& e : finding.evidence) {
    out.push_back(e.block);
  }
  return out;
}

bool cites(const ConsistencyFinding& finding, std::size_t block) {
  const std::vector<std::size_t> blocks = evidence_blocks(finding);
  return std::ranges::find(blocks, block) != blocks.end();
}

// design.md 1.1 problem 2: the summary says 급가속 2회, the event list has no 급가속 item.
TEST(ConsistencyTest, SummaryCountWithNoMatchingListItem) {
  std::vector<ScreenBlock> blocks{
      block("급가속 2회", kSummaryBox),
      block("급제동 1회", kSecondSummaryBox),
  };
  add_event_list(blocks, {"급제동", "과속 경고", "차선 이탈 경고"});

  const auto findings = check(blocks);
  ASSERT_EQ(findings.size(), 1U);
  const auto* mismatch = std::get_if<CountMismatch>(&findings.at(0).what);
  ASSERT_NE(mismatch, nullptr);
  EXPECT_EQ(mismatch->label, "급가속");
  EXPECT_EQ(mismatch->summary_count, 2);
  EXPECT_EQ(mismatch->list_items, 0);
  EXPECT_FALSE(mismatch->list_truncated);
  EXPECT_EQ(findings.at(0).scene_id, kScene);
  EXPECT_TRUE(cites(findings.at(0), 0));
}

// Precision 0.05 on the eval screens: the rule cannot tell a total ("멤버 12명") from a list.
TEST(ConsistencyTest, CountMismatchIsOffByDefault) {
  std::vector<ScreenBlock> blocks{
      block("급가속 2회", kSummaryBox),
      block("급제동 1회", kSecondSummaryBox),
  };
  add_event_list(blocks, {"급제동", "과속 경고", "차선 이탈 경고"});
  EXPECT_TRUE(check(blocks, kThresholds).empty());
}

TEST(ConsistencyTest, SummaryCountBelowListItems) {
  const float summary_confidence = 0.9F;
  std::vector<ScreenBlock> blocks{block("급가속 2회", kSummaryBox, summary_confidence)};
  add_event_list(blocks, {"급가속", "급제동", "급가속", "급가속"});

  const auto findings = check(blocks);
  ASSERT_EQ(findings.size(), 1U);
  const auto* mismatch = std::get_if<CountMismatch>(&findings.at(0).what);
  ASSERT_NE(mismatch, nullptr);
  EXPECT_EQ(mismatch->label, "급가속");
  EXPECT_EQ(mismatch->summary_count, 2);
  EXPECT_EQ(mismatch->list_items, 3);
  EXPECT_FALSE(mismatch->list_truncated);
  EXPECT_DOUBLE_EQ(findings.at(0).confidence, summary_confidence);
  // The summary and the three 급가속 items.
  EXPECT_EQ(evidence_blocks(findings.at(0)), (std::vector<std::size_t>{0, 2, 6, 8}));
}

TEST(ConsistencyTest, SummaryCountMatchingTheListIsSilent) {
  std::vector<ScreenBlock> blocks{
      block("급가속 2회", kSummaryBox),
      block("급제동 1회", kSecondSummaryBox),
  };
  add_event_list(blocks, {"급가속", "급제동", "급가속"});
  EXPECT_TRUE(check(blocks).empty());
}

TEST(ConsistencyTest, SummaryNextToAnUnrelatedListIsSilent) {
  // Nothing in the destination list names any summary on the screen.
  std::vector<ScreenBlock> blocks{block("급가속 2회", kSummaryBox)};
  add_event_list(blocks, {"서울숲", "성수동 카페거리", "한강 쉼터 주차장"});
  EXPECT_TRUE(check(blocks).empty());
}

TEST(ConsistencyTest, SummaryCountTooLargeForACountIsSilent) {
  // OCR digits can be any length; an int cannot hold this count.
  std::vector<ScreenBlock> blocks{block("급가속 99999999999회", kSummaryBox)};
  add_event_list(blocks, {"급가속", "급제동", "급가속"});
  EXPECT_TRUE(check(blocks).empty());
}

// Driving apps list 급가속, 급감속 and 급제동 side by side; one jamo apart is another event.
TEST(ConsistencyTest, ListItemsOneSyllableApartAreOtherEvents) {
  std::vector<ScreenBlock> blocks{
      block("급가속 2회", kSummaryBox),
      block("급제동 1회", kSecondSummaryBox),
  };
  add_event_list(blocks, {"급감속", "급감속", "급제동"});

  const auto findings = check(blocks);
  ASSERT_EQ(findings.size(), 1U);
  const auto* mismatch = std::get_if<CountMismatch>(&findings.at(0).what);
  ASSERT_NE(mismatch, nullptr);
  EXPECT_EQ(mismatch->label, "급가속");
  EXPECT_EQ(mismatch->summary_count, 2);
  EXPECT_EQ(mismatch->list_items, 0);
}

TEST(ConsistencyTest, TruncatedListHalvesConfidence) {
  // The next row would start below the frame: the list may scroll (design.md 7.8 step 3).
  const float summary_confidence = 0.9F;
  const int near_bottom = 760;
  std::vector<ScreenBlock> blocks{block("급가속 2회", kSummaryBox, summary_confidence)};
  add_event_list(blocks, {"급가속", "급제동", "급가속", "급가속"}, near_bottom);

  const auto findings = check(blocks);
  ASSERT_EQ(findings.size(), 1U);
  const auto* mismatch = std::get_if<CountMismatch>(&findings.at(0).what);
  ASSERT_NE(mismatch, nullptr);
  EXPECT_EQ(mismatch->list_items, 3);
  EXPECT_TRUE(mismatch->list_truncated);
  EXPECT_DOUBLE_EQ(findings.at(0).confidence, summary_confidence * 0.5);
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

TEST(ConsistencyTest, LabelsOneSyllableApartAreNotOneLabel) {
  const std::vector<ScreenBlock> blocks{
      block("급가속 2회", kSummaryBox),
      block("급감속 1회", kSecondSummaryBox),
  };
  EXPECT_TRUE(check(blocks).empty());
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

// 도착지 is a word with 도착 inside, not the state 도착 with a bullet read as a letter.
TEST(ConsistencyTest, WordHoldingAStateIsNotTheState) {
  const std::vector<ScreenBlock> blocks{
      block("도착지", {.x = 459, .y = 186, .w = 59, .h = 24}),
      block("• 주행 중", {.x = 558, .y = 185, .w = 77, .h = 26}),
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
