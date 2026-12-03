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

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/shared/report_names.h"
#include "test_snapshot.h"

namespace democue::compare {
namespace {

using test::final_at;
using test::kColumnWidth;
using test::kColumnX;
using test::kHeight;
using test::kRowHeight;
using test::kWidth;
using test::ready;
using test::speech_of;
using test::sync_of;
using test::unmatched;

constexpr std::int64_t kDrivingSceneId = 44;
constexpr std::int64_t kDrivingEndMs = 8000;
constexpr std::int64_t kArrivalSceneId = 46;
constexpr std::int64_t kSettingsEndMs = 14000;
constexpr std::int64_t kArrivalStartMs = 20000;
constexpr std::int64_t kArrivalEndMs = 28000;
constexpr int kSubtitleX = 660;
constexpr int kSubtitleY = 1000;
constexpr int kSubtitleWidth = 600;

const ShiftProbe& shift_of(const SyncScore& sync) {
  assert(sync.shift.has_value());
  return *sync.shift;
}

Scene driving() {
  return ready(kDrivingSceneId, 0, kDrivingEndMs,
               {"정차 중", "잠깐 멈췄어요", "아직 미정", "가는 길"});
}
constexpr std::string_view kArrival = "도착 후에는 점수만 남기지 않습니다";

// The arrival screen of the same demo, two scenes past where the 10 s shift probe can reach from
// the narration at 1 s (the probe also sees the scene after the one playing).
Scene arrival() {
  return ready(kArrivalSceneId, kArrivalStartMs, kArrivalEndMs, {"도착 완료", "점수 기록 남기기"});
}

// Requirement example 1 (design.md 1.1, 7.6): the arrival narration over the driving screen, in a
// session that shows the arrival words later.
TEST(AnalyzeTest, ArrivalNarrationOverDrivingScreenIsAContentMismatch) {
  const Snapshot snapshot{
      .scenes =
          {
              driving(),
              ready(45, kDrivingEndMs, kSettingsEndMs, {"설정"}),
              ready(47, kSettingsEndMs, kArrivalStartMs, {"음성 안내"}),
              arrival(),
          },
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  ASSERT_EQ(report.checks.size(), 1U);
  const SyncScore& sync = sync_of(report.checks.at(0));
  EXPECT_EQ(sync.score, 0.0);
  EXPECT_EQ(unmatched(sync), (std::vector<std::string>{"도착", "점수", "남기지"}));
  EXPECT_EQ(sync.scene_id, std::optional<std::int64_t>(44));
  EXPECT_EQ(report.checks.at(0).cause, Cause::kContent);
  ASSERT_EQ(report.items.size(), 1U);
  EXPECT_EQ(report.items.at(0).type, ItemType::kContentSync);
  EXPECT_EQ(report.items.at(0).t_ms, 1000);
}

// The same narration in a session where no screen ever shows its words: most likely an
// explanation, reported apart and below content.
TEST(AnalyzeTest, NarrationNoScreenShowsIsOffScreen) {
  const Snapshot snapshot{
      .scenes = {driving()},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  ASSERT_EQ(report.checks.size(), 1U);
  EXPECT_TRUE(sync_of(report.checks.at(0)).off_screen);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kOffScreen);
  ASSERT_EQ(report.items.size(), 1U);  // still reported, for the agent to judge
  EXPECT_EQ(report.items.at(0).type, ItemType::kContentSync);
  EXPECT_LT(report.items.at(0).severity, 0.5);
}

constexpr std::string_view kStopScreen =
    "정차 화면에서는 최근 이벤트와 영역별 점수를 볼 수 있습니다";

// Narration summarizes its page: words the page does not show do not fail it while no other
// screen fits the sentence better (owner decision 2026-12-01).
TEST(AnalyzeTest, SummaryWithWordsThePageDoesNotShowFitsItsPage) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 8000, {"정차 중", "영역별 점수", "76점"}),
              ready(1, 8000, 16000, {"설정", "음성 안내"}),
          },
      .finals = {final_at(1000, kStopScreen)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  const SyncScore& sync = sync_of(report.checks.at(0));
  EXPECT_LT(sync.score, kThresholds.sync);  // most of its words are not on the page
  EXPECT_TRUE(sync.ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
}

TEST(AnalyzeTest, SummaryThatFitsAnotherPageBetterIsAnIssue) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 8000, {"설정", "정차 중"}),
              ready(1, 8000, 14000, {"음성 안내"}),
              ready(2, 14000, 20000, {"도움말"}),
              ready(3, 20000, 28000, {"정차 중", "영역별 점수", "76점"}),
          },
      .finals = {final_at(1000, kStopScreen)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  EXPECT_FALSE(sync_of(report.checks.at(0)).ok);
  EXPECT_NE(report.checks.at(0).cause, Cause::kNone);
}

// The page comes back later and OCR reads more of it then: the sentence still fits the page that
// is playing, since both scenes show the same page.
TEST(AnalyzeTest, SummaryOfAPageShownAgainLaterFitsItsPage) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 8000, {"정차 중", "영역별 점수"}),
              ready(1, 8000, 14000, {"설정"}),
              ready(2, 14000, 20000, {"음성 안내"}),
              ready(3, 20000, 28000, {"정차 중", "영역별 점수", "최근 이벤트", "76점"}),
          },
      .finals = {final_at(1000, kStopScreen)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  EXPECT_TRUE(sync_of(report.checks.at(0)).ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
}

// Words of the sentence are spread over the two screens in its window, enough to pass a score
// that pools them, but one page elsewhere shows the sentence whole (E1 +10 s, E2).
TEST(AnalyzeTest, WordsSpreadOverTheScreensInTheWindowDoNotPassTheWrongPage) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 6000, {"서울숲 도착 예정 시간", "남은 거리", "배터리 충전"}),
              ready(1, 6000, 12000, {"설정"}),
              ready(2, 12000, 18000, {"주행 중", "서울숲 남은 거리"}),
              ready(3, 18000, 24000, {"배터리 충전 시간", "주행 기록"}),
          },
      .finals = {final_at(14000, "서울숲 도착 예정 시간과 남은 거리 배터리 충전 상태")},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  const SyncScore& sync = sync_of(report.checks.at(0));
  EXPECT_GE(sync.score, kThresholds.sync);  // the pooled words alone would pass
  EXPECT_FALSE(sync.ok);
  EXPECT_NE(report.checks.at(0).cause, Cause::kNone);
}

constexpr std::string_view kStopScreenAndMore =
    "정차 화면에서는 최근 이벤트와 영역별 기록, 음성 안내를 보고 운전 습관 변화의 가능성도 "
    "확인합니다";

// A page elsewhere that fits only a little better is no evidence: two screens of one app share
// words, and OCR misses some on any screen.
TEST(AnalyzeTest, PageElsewhereFittingOnlySlightlyBetterIsNoIssue) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 8000, {"정차 중", "최근 이벤트", "영역별 기록", "음성 안내"}),
              ready(1, 8000, 14000, {"설정"}),
              ready(2, 14000, 20000, {"도움말"}),
              ready(3, 20000, 28000,
                    {"정차 화면", "최근 이벤트 목록", "영역별 기록 보기", "음성 안내 켜기"}),
          },
      .finals = {final_at(1000, kStopScreenAndMore)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  const SyncScore& sync = sync_of(report.checks.at(0));
  EXPECT_LT(sync.score, kThresholds.sync);
  EXPECT_TRUE(sync.ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
}

TEST(AnalyzeTest, ScriptReadAsWrittenOverTheRightScreenIsNoIssue) {
  const std::vector<std::string> script{"급가속이 2회 감지됐어요"};
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 5000, {"오늘의 운전", "급가속 2회"})},
      .finals = {final_at(500, "급가속이 두 번 감지됐어요")},
  };
  const Report report = analyze(snapshot, ScriptLines{script}, kThresholds);
  ASSERT_EQ(report.checks.size(), 1U);
  EXPECT_TRUE(speech_of(report.checks.at(0)).ok);
  EXPECT_TRUE(sync_of(report.checks.at(0)).ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
  EXPECT_TRUE(report.items.empty());
}

// A demo announces its next step before showing it (owner decision 2026-12-02).
TEST(AnalyzeTest, SpeechAnnouncingTheNextScreenIsNoIssue) {
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 6000, {"쉼터 추천"}), ready(1, 6000, 12000, {"급가속 알림"})},
      .finals = {final_at(3000, "급가속 알림이 떠요")},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  const SyncScore& sync = sync_of(report.checks.at(0));
  EXPECT_TRUE(sync.ok);
  EXPECT_EQ(sync.scene_id, std::optional<std::int64_t>(1));
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
}

TEST(AnalyzeTest, SpeechTwoScreensAheadIsScreenTiming) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 6000, {"쉼터 추천"}),
              ready(1, 6000, 12000, {"설정 저장"}),
              ready(2, 12000, 18000, {"급가속 알림"}),
          },
      .finals = {final_at(3000, "급가속 알림이 떠요")},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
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
  const Report report = analyze(snapshot, ScriptLines{script}, kThresholds);
  EXPECT_FALSE(speech_of(report.checks.at(0)).ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kTts);
  ASSERT_EQ(report.items.size(), 1U);
  EXPECT_EQ(report.items.at(0).type, ItemType::kSpeechFidelity);
}

// E2: the two sentences were heard in each other's place. Comparison 1 still finds both, so the
// TTS is not blamed. The one heard early announces the next screen and is fine; the one heard
// after its screen left is not.
TEST(AnalyzeTest, SentencesHeardOutOfOrderKeepFullCoverage) {
  const std::vector<std::string> script{"쉼터를 추천해 드려요", "급가속 알림이 떠요"};
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 6000, {"쉼터 추천"}), ready(1, 6000, 12000, {"급가속 알림"})},
      .finals = {final_at(1500, "급가속 알림이 떠요"), final_at(8000, "쉼터를 추천해 드려요")},
  };
  const Report report = analyze(snapshot, ScriptLines{script}, kThresholds);
  ASSERT_EQ(report.checks.size(), 2U);
  for (const NarrationCheck& check : report.checks) {
    EXPECT_EQ(speech_of(check).alignment.coverage, 1.0);
    EXPECT_NE(check.cause, Cause::kTts);
  }
  // Checks come in heard order.
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);  // 급가속, heard early
  EXPECT_NE(report.checks.at(1).cause, Cause::kNone);  // 쉼터, heard late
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
  const Report report = analyze(snapshot, ScriptLines{script}, kThresholds);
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
  const Report report = analyze(snapshot, ScriptLines{script}, kThresholds);
  ASSERT_EQ(report.checks.size(), 3U);
  const auto third = std::ranges::find_if(report.checks, [](const NarrationCheck& c) {
    return std::get<ScriptLine>(speech_of(c).unit).index == 2;
  });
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
  const Report report = analyze(snapshot, ScriptLines{script}, kThresholds);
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
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  EXPECT_EQ(sync_of(report.checks.at(0)).score, 0.0);
  // Only the subtitle holds the words, so no screen does.
  EXPECT_EQ(report.checks.at(0).cause, Cause::kOffScreen);
}

TEST(AnalyzeTest, DroppedOcrMeansTheUnitCannotBeChecked) {
  const Snapshot snapshot{
      .scenes = {{.scene_id = 0, .t_start_ms = 0, .t_end_ms = 8000, .ocr = NoOcr::kDropped}},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  EXPECT_EQ(std::get<NotComparable>(report.checks.at(0).screen), NotComparable::kNoOcr);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kUnknown);
}

// A scene that never settled (scrolling) was not read, so the unit is unchecked, not "no text".
TEST(AnalyzeTest, UnstableSceneMeansTheUnitCannotBeChecked) {
  const Snapshot snapshot{
      .scenes = {{.scene_id = 0, .t_start_ms = 0, .t_end_ms = 8000, .ocr = NoOcr::kUnstable}},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  EXPECT_EQ(std::get<NotComparable>(report.checks.at(0).screen), NotComparable::kNoOcr);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kUnknown);
}

// Scene 1 was never read: the narration may describe it, so a failed match is unchecked, not
// content (design.md 7.6 "판정 근거 부족").
// The verdict is unknown, but the score and terms on the read scene stay as its evidence.
TEST(AnalyzeTest, FailedMatchBesideAnUnreadSceneCannotBeChecked) {
  const Snapshot snapshot{
      .scenes =
          {
              ready(0, 0, 5000, {"도착 예정", "가는 길"}),
              {.scene_id = 1, .t_start_ms = 5000, .t_end_ms = 10000, .ocr = NoOcr::kDropped},
          },
      .finals = {final_at(4800, kArrival)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  const auto& unread = std::get<UnreadShortfall>(report.checks.at(0).screen);
  EXPECT_GT(unread.read.score, 0);
  EXPECT_LT(unread.read.score, kThresholds.sync);
  EXPECT_EQ(unread.read.scene_id, 0);
  EXPECT_EQ(unmatched(unread.read), (std::vector<std::string>{"점수", "남기지"}));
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
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
  EXPECT_TRUE(sync_of(report.checks.at(0)).ok);
  EXPECT_EQ(report.checks.at(0).cause, Cause::kNone);
}

TEST(AnalyzeTest, ScreenWithoutTextIsNotComparable) {
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 8000, {"Q", "+"})},
      .finals = {final_at(1000, kArrival)},
  };
  const Report report = analyze(snapshot, HeardSentences{}, kThresholds);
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
  EXPECT_TRUE(analyze(snapshot, HeardSentences{}, kThresholds).findings.empty());
  const Report report = analyze(snapshot, HeardSentences{}, with_count_mismatch);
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
