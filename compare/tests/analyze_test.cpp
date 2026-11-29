#include <gtest/gtest.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/speech.h"

namespace democue::compare {
namespace {

constexpr std::int64_t kWordMs = 400;
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
constexpr int kRowHeight = 40;
constexpr std::int64_t kDrivingSceneId = 44;
constexpr std::int64_t kDrivingEndMs = 8000;
constexpr int kColumnX = 100;
constexpr int kColumnWidth = 300;
constexpr int kSubtitleX = 660;
constexpr int kSubtitleY = 1000;
constexpr int kSubtitleWidth = 600;

// A scene whose OCR read `texts`, one block per row from the top left.
Scene ready(std::int64_t id, std::int64_t t0, std::int64_t t1, std::vector<std::string> texts) {
  OcrResult ocr{.image_w = kWidth, .image_h = kHeight, .blocks = {}};
  int y = 0;
  for (std::string& text : texts) {
    ocr.blocks.push_back({
        .text = std::move(text),
        .confidence = 1,
        .box = {.x = kColumnX, .y = y, .w = kColumnWidth, .h = kRowHeight},
    });
    y += 2 * kRowHeight;
  }
  return {.scene_id = id, .t_start_ms = t0, .t_end_ms = t1, .ocr = std::move(ocr)};
}

Utterance final_at(std::int64_t t0, std::string_view text) {
  Utterance u;
  u.t_start_ms = t0;
  u.text = text;
  std::int64_t t = t0;
  for (const std::string& w : split_words(text)) {
    u.words.push_back({.text = w, .t_start_ms = t, .t_end_ms = t + kWordMs, .prob = 1});
    t += kWordMs;
  }
  u.t_end_ms = t;
  u.final = FinalInfo{};
  return u;
}

const SyncScore& sync_of(const NarrationCheck& check) { return std::get<SyncScore>(check.screen); }

std::vector<std::string> unmatched(const SyncScore& sync) {
  std::vector<std::string> out;
  for (const TermEvidence& t : sync.terms) {
    if (!t.match) {
      out.push_back(t.term);
    }
  }
  return out;
}

const SpeechCheck& speech_of(const NarrationCheck& check) {
  assert(check.speech.has_value());
  return *check.speech;
}

const ShiftProbe& shift_of(const SyncScore& sync) {
  assert(sync.shift.has_value());
  return *sync.shift;
}

Scene driving() {
  return ready(kDrivingSceneId, 0, kDrivingEndMs,
               {"정차 중", "잠깐 멈췄어요", "아직 미정", "가는 길"});
}
constexpr std::string_view kArrival = "도착 후에는 점수만 남기지 않습니다";

// Requirement example 1 (design.md 1.1, 7.6): the arrival narration over the driving screen.
TEST(AnalyzeTest, ArrivalNarrationOverDrivingScreenIsAContentMismatch) {
  const Snapshot snapshot{
      .scenes = {driving()},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, {}, kThresholds);
  ASSERT_EQ(report.checks.size(), 1U);
  const SyncScore& sync = sync_of(report.checks.at(0));
  EXPECT_EQ(sync.score, 0.0);
  EXPECT_EQ(unmatched(sync), (std::vector<std::string>{"도착", "점수", "남기"}));
  EXPECT_EQ(sync.scene_id, std::optional<std::int64_t>(44));
  EXPECT_EQ(report.checks.at(0).cause, Cause::kContent);
  ASSERT_EQ(report.items.size(), 1U);
  EXPECT_EQ(report.items.at(0).type, ItemType::kContentSync);
  EXPECT_EQ(report.items.at(0).t_ms, 1000);
}

TEST(AnalyzeTest, ScriptReadAsWrittenOverTheRightScreenIsNoIssue) {
  const std::vector<std::string> script{"급가속이 2회 감지됐어요"};
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 5000, {"오늘의 운전", "급가속 2회"})},
      .finals = {final_at(500, "급가속이 두 번 감지됐어요")},
  };
  const Report report = analyze(snapshot, script, kThresholds);
  ASSERT_EQ(report.checks.size(), 1U);
  EXPECT_TRUE(speech_of(report.checks.at(0)).ok);
  EXPECT_TRUE(sync_of(report.checks.at(0)).ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
  EXPECT_TRUE(report.items.empty());
}

TEST(AnalyzeTest, SpeechHeardBeforeItsScreenIsScreenTiming) {
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 6000, {"쉼터 추천"}), ready(1, 6000, 12000, {"급가속 알림"})},
      .finals = {final_at(3000, "급가속 알림이 떠요")},
  };
  const Report report = analyze(snapshot, {}, kThresholds);
  const SyncScore& sync = sync_of(report.checks.at(0));
  EXPECT_FALSE(sync.ok);
  EXPECT_GT(shift_of(sync).best_shift_ms, 0);  // the screen came later than the speech
  EXPECT_EQ(report.checks.at(0).cause, Cause::kScreenTiming);
}

TEST(AnalyzeTest, WrongWordFromTheTtsIsASpeechFidelityIssueOnly) {
  const std::vector<std::string> script{"서울숲 경로를 안내해요"};
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 5000, {"서울숲 가는 길"})},
      .finals = {final_at(500, "남산 경로를 안내해요")},
  };
  const Report report = analyze(snapshot, script, kThresholds);
  EXPECT_FALSE(speech_of(report.checks.at(0)).ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kTts);
  ASSERT_EQ(report.items.size(), 1U);
  EXPECT_EQ(report.items.at(0).type, ItemType::kSpeechFidelity);
}

// E2: the two sentences were heard in each other's place. Comparison 1 still finds both, so the
// TTS is not blamed.
TEST(AnalyzeTest, SentencesHeardOutOfOrderKeepFullCoverage) {
  const std::vector<std::string> script{"쉼터를 추천해 드려요", "급가속 알림이 떠요"};
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 6000, {"쉼터 추천"}), ready(1, 6000, 12000, {"급가속 알림"})},
      .finals = {final_at(1500, "급가속 알림이 떠요"), final_at(8000, "쉼터를 추천해 드려요")},
  };
  const Report report = analyze(snapshot, script, kThresholds);
  ASSERT_EQ(report.checks.size(), 2U);
  for (const NarrationCheck& check : report.checks) {
    EXPECT_EQ(speech_of(check).alignment.coverage, 1.0);
    EXPECT_NE(check.cause, Cause::kTts);
    EXPECT_NE(check.cause, Cause::kNone);
  }
}

// design.md 7.7: the monotone alignment puts the second sentence on the earlier screen that shows
// its words, 3.6 s before the end of that screen.
TEST(AnalyzeTest, SceneAlignmentReportsHowFarASentenceIsFromItsScreen) {
  const std::vector<std::string> script{"급가속 알림이 떠요", "쉼터를 추천해 드려요"};
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 10000, {"급가속 알림", "쉼터 추천"}),
              ready(1, 10000, 20000, {"설정 화면 밝기"}),
          },
      .finals = {final_at(2000, "급가속 알림이 떠요"), final_at(13000, "쉼터를 추천해 드려요")},
  };
  const Report report = analyze(snapshot, script, kThresholds);
  ASSERT_EQ(report.checks.size(), 2U);
  EXPECT_FALSE(report.checks.at(0).dtw_offset_ms.has_value());
  EXPECT_EQ(report.checks.at(1).dtw_offset_ms, std::optional<std::int64_t>(-3600));
}

// The same sentence said twice is checked twice; the second time it plays over the wrong screen.
TEST(AnalyzeTest, ALineSaidTwiceIsCheckedAtEachTime) {
  const std::vector<std::string> script{
      "급가속 알림이 떠요",
      "쉼터를 추천해 드려요",
      "급가속 알림이 떠요",
  };
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 6000, {"급가속 알림"}),
              ready(1, 6000, 12000, {"쉼터 추천"}),
              ready(2, 12000, 18000, {"설정 화면 밝기"}),
          },
      .finals =
          {
              final_at(500, "급가속 알림이 떠요"),
              final_at(6500, "쉼터를 추천해 드려요"),
              final_at(13000, "급가속 알림이 떠요"),
          },
  };
  const Report report = analyze(snapshot, script, kThresholds);
  ASSERT_EQ(report.checks.size(), 3U);
  const auto third = std::ranges::find_if(
      report.checks, [](const NarrationCheck& c) { return c.speech->line == 2; });
  ASSERT_NE(third, report.checks.end());
  EXPECT_EQ(third->t_ms, 13000);
  EXPECT_NE(third->cause, Cause::kNone);
}

TEST(AnalyzeTest, UnspokenLineIsAllMissing) {
  const std::vector<std::string> script{"쉼터를 추천해 드려요", "급가속 알림이 떠요"};
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 6000, {"쉼터 추천"})},
      .finals = {final_at(500, "쉼터를 추천해 드려요")},
  };
  const Report report = analyze(snapshot, script, kThresholds);
  const NarrationCheck& unspoken = report.checks.at(1);
  EXPECT_FALSE(unspoken.heard.has_value());
  EXPECT_EQ(speech_of(unspoken).alignment.missing, 3);
  EXPECT_EQ(unspoken.cause, Cause::kTts);
}

// D-15: a burned-in subtitle repeats the narration; it must not count as the screen agreeing.
TEST(AnalyzeTest, SubtitleRepeatingTheNarrationIsNotScreenEvidence) {
  Scene scene = driving();
  std::get<OcrResult>(scene.ocr).blocks.push_back({
      .text = std::string(kArrival),
      .confidence = 1,
      .box = {.x = kSubtitleX, .y = kSubtitleY, .w = kSubtitleWidth, .h = kRowHeight},
  });
  const Snapshot snapshot{
      .scenes = {scene},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, {}, kThresholds);
  EXPECT_EQ(sync_of(report.checks.at(0)).score, 0.0);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kContent);
}

TEST(AnalyzeTest, DroppedOcrMeansTheUnitCannotBeChecked) {
  const Snapshot snapshot{
      .scenes = {{.scene_id = 0, .t_start_ms = 0, .t_end_ms = 8000, .ocr = NoOcr::kDropped}},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, {}, kThresholds);
  EXPECT_EQ(std::get<NotComparable>(report.checks.at(0).screen), NotComparable::kNoOcr);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kUnknown);
}

// A scene that never settled (scrolling) was not read, so the unit is unchecked, not "no text".
TEST(AnalyzeTest, UnstableSceneMeansTheUnitCannotBeChecked) {
  const Snapshot snapshot{
      .scenes = {{.scene_id = 0, .t_start_ms = 0, .t_end_ms = 8000, .ocr = NoOcr::kUnstable}},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, {}, kThresholds);
  EXPECT_EQ(std::get<NotComparable>(report.checks.at(0).screen), NotComparable::kNoOcr);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kUnknown);
}

// Scene 1 was never read: the narration may describe it, so a failed match is unchecked, not
// content (design.md 7.6 "판정 근거 부족").
TEST(AnalyzeTest, FailedMatchBesideAnUnreadSceneCannotBeChecked) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 5000, {"정차 중", "가는 길"}),
              {.scene_id = 1, .t_start_ms = 5000, .t_end_ms = 10000, .ocr = NoOcr::kDropped},
          },
      .finals = {final_at(5200, kArrival)},
  };
  const Report report = analyze(snapshot, {}, kThresholds);
  EXPECT_EQ(std::get<NotComparable>(report.checks.at(0).screen), NotComparable::kNoOcr);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kUnknown);
}

TEST(AnalyzeTest, MatchBesideAnUnreadSceneStillPasses) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 5000, {"오늘의 운전", "급가속 2회"}),
              {.scene_id = 1, .t_start_ms = 5000, .t_end_ms = 10000, .ocr = NoOcr::kDropped},
          },
      .finals = {final_at(4000, "급가속이 두 번 감지됐어요")},
  };
  const Report report = analyze(snapshot, {}, kThresholds);
  EXPECT_TRUE(sync_of(report.checks.at(0)).ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
}

TEST(AnalyzeTest, ScreenWithoutTextIsNotComparable) {
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 8000, {"Q", "+"})},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, {}, kThresholds);
  EXPECT_EQ(std::get<NotComparable>(report.checks.at(0).screen), NotComparable::kNoScreenText);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
  EXPECT_TRUE(report.items.empty());
}

// A block in a grid of kColumnWidth columns and kRowHeight rows.
ScreenBlock block_at(std::string text, int column, int row) {
  return {
      .text = std::move(text),
      .confidence = 1,
      .box =
          {
              .x = kColumnX + (column * kColumnWidth),
              .y = row * kRowHeight,
              .w = kColumnWidth,
              .h = kRowHeight,
          },
  };
}

// Requirement example 2 (design.md 1.1): the summary says 급가속 2회 and the event list on the same
// screen has no 급가속 item. The report places the finding at its scene. count_mismatch is off by
// default (compare-stage5.md) and turned on here.
TEST(AnalyzeTest, SummaryCountMissingFromTheEventListIsReported) {
  constexpr int kListRow = 4;  // the event list starts below the summary row
  OcrResult ocr{
      .image_w = kWidth,
      .image_h = kHeight,
      .blocks =
          {
              block_at("급가속 2회", 0, 1),
              block_at("급제동 1회", 2, 1),
              block_at("급제동 · 오후 3:02", 0, kListRow),
              block_at("과속 경고 · 오후 3:10", 0, kListRow + 2),
              block_at("과속 경고 · 오후 3:21", 0, kListRow + 4),
          },
  };
  const Snapshot snapshot{
      .scenes = {{.scene_id = 3, .t_start_ms = 2000, .t_end_ms = 8000, .ocr = std::move(ocr)}},
      .finals = {},
  };
  Thresholds with_count_mismatch = kThresholds;
  with_count_mismatch.count_mismatch = true;
  EXPECT_TRUE(analyze(snapshot, {}, kThresholds).findings.empty());
  const Report report = analyze(snapshot, {}, with_count_mismatch);
  ASSERT_EQ(report.findings.size(), 1U);
  const auto& mismatch = std::get<CountMismatch>(report.findings.at(0).what);
  EXPECT_EQ(mismatch.label, "급가속");
  EXPECT_EQ(mismatch.summary_count, 2);
  EXPECT_EQ(mismatch.list_items, 0);
  ASSERT_EQ(report.items.size(), 1U);
  EXPECT_EQ(report.items.at(0).type, ItemType::kInternalConsistency);
  EXPECT_EQ(report.items.at(0).t_ms, 2000);
}

}  // namespace
}  // namespace democue::compare
