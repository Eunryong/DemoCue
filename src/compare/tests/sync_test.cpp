#include "sync.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/speech.h"
#include "democue_test/kiwi_morphs.h"
#include "terms.h"

namespace democue::compare {
namespace {

constexpr std::int64_t kWordMs = 400;
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
constexpr int kColumnWidth = 300;
constexpr int kRowHeight = 40;

Scene ready(std::int64_t id, std::int64_t t0, std::int64_t t1, std::vector<std::string> texts) {
  OcrResult ocr{.image_w = kWidth, .image_h = kHeight, .blocks = {}, .pictures = {}};
  int y = 0;
  for (std::string& text : texts) {
    ocr.blocks.push_back({
        .text = std::move(text),
        .confidence = 1,
        .box = {.x = 0, .y = y, .w = kColumnWidth, .h = kRowHeight},
    });
    y += 2 * kRowHeight;
  }
  return {.scene_id = id, .t_start_ms = t0, .t_end_ms = t1, .ocr = std::move(ocr), .motions = {}};
}

// Comparison 2 of `text` heard from `start` over `scenes`.
SyncScore score(const std::vector<Scene>& scenes, std::int64_t start, const std::string& text) {
  const Screens screens = read_screens(scenes);
  std::vector<Word> words;
  std::int64_t t = start;
  for (const std::string& w : split_words(text)) {
    words.push_back({
        .text = w,
        .t_start_ms = t,
        .t_end_ms = t + kWordMs,
        .prob = 1,
        .morphs = democue::test::kiwi_morphs(w),
    });
    t += kWordMs;
  }
  UnitTerms unit{.terms = content_terms(words), .rows = {}};
  std::vector<std::u32string> norms;
  for (const Term& term : unit.terms) {
    unit.rows.push_back(norms.size());
    norms.push_back(term.norm);
  }
  const MatchTable table = build_match_table(norms, screens, kThresholds);
  return std::get<SyncScore>(score_unit(unit, {.text = "", .t_start_ms = start, .t_end_ms = t},
                                        table, screens, kThresholds));
}

MatchedBlock match_of(const TermEvidence& term) {
  EXPECT_TRUE(term.match.has_value()) << term.term;
  return term.match.value_or(MatchedBlock{});
}

constexpr Box kPictureBox{.x = 10, .y = 20, .w = 30, .h = 40};

Scene with_picture(Scene scene, std::string cls, float score) {
  std::get<OcrResult>(scene.ocr).pictures.push_back(
      {.cls = std::move(cls), .score = score, .box = kPictureBox});
  return scene;
}

MatchedPicture picture_of(const TermEvidence& term) {
  EXPECT_TRUE(term.picture.has_value()) << term.term;
  return term.picture.value_or(MatchedPicture{});
}

TEST(SyncTest, APictureTheNarrationNamesMatchesWithoutScreenText) {
  const SyncScore sync = score({with_picture(ready(0, 0, 8000, {"서울숲 가는 길"}), "map", 0.25F)},
                               1000, "지도에서 서울숲 가는 길을 보여줘요");
  ASSERT_FALSE(sync.terms.empty());
  const TermEvidence& map = sync.terms.front();
  EXPECT_EQ(map.term, "지도");
  EXPECT_FALSE(map.match.has_value());
  const MatchedPicture picture = picture_of(map);
  EXPECT_EQ(picture.scene_id, 0);
  EXPECT_EQ(picture.picture.cls, "map");
  EXPECT_EQ(picture.picture.box.w, kPictureBox.w);
  EXPECT_TRUE(sync.ok);
}

TEST(SyncTest, APictureUnderItsClassThresholdDoesNotMatch) {
  const SyncScore sync = score({with_picture(ready(0, 0, 8000, {"서울숲 가는 길"}), "map", 0.15F)},
                               1000, "지도에서 서울숲 가는 길을 보여줘요");
  ASSERT_FALSE(sync.terms.empty());
  EXPECT_FALSE(sync.terms.front().picture.has_value());
  EXPECT_FALSE(sync.terms.front().match.has_value());
}

TEST(SyncTest, OnlyTheNamedClassCounts) {
  const SyncScore sync = score({with_picture(ready(0, 0, 8000, {"서울숲 가는 길"}), "chart", 0.9F)},
                               1000, "지도에서 서울숲 가는 길을 보여줘요");
  ASSERT_FALSE(sync.terms.empty());
  EXPECT_FALSE(sync.terms.front().picture.has_value());
}

TEST(SyncTest, NothingOnTheScreenMatchesTheArrivalNarration) {
  const SyncScore sync =
      score({ready(0, 0, 8000, {"정차 중", "잠깐 멈췄어요", "아직 미정", "가는 길"})}, 1000,
            "도착 후에는 점수만 남기지 않습니다");
  EXPECT_EQ(sync.score, 0.0);
  EXPECT_FALSE(sync.ok);
  ASSERT_EQ(sync.terms.size(), 3U);
  for (const TermEvidence& term : sync.terms) {
    EXPECT_FALSE(term.match.has_value()) << term.term;
  }
}

TEST(SyncTest, OneSyllableOcrSlipStillMatches) {
  const SyncScore sync = score({ready(0, 0, 8000, {"급가송 감지 안내"})}, 1000, "급가속 감지");
  EXPECT_TRUE(sync.ok);
  ASSERT_FALSE(sync.terms.empty());
  EXPECT_EQ(match_of(sync.terms.front()).ocr_text, "급가송 감지 안내");
}

// A number must match a whole number on screen; jamo similarity alone rates "2회" inside
// "급가속 12회" at 1.0 and "8.7km" against "7.8 km" at 0.83.
TEST(SyncTest, NumbersMatchOnlyWholeEqualNumbers) {
  EXPECT_FALSE(score({ready(0, 0, 8000, {"급가속 12회"})}, 1000, "2회").ok);
  EXPECT_FALSE(score({ready(0, 0, 8000, {"남은 거리 7.8 km"})}, 1000, "8.7km").ok);
  EXPECT_FALSE(score({ready(0, 0, 8000, {"30분 남음"})}, 1000, "20분").ok);
  EXPECT_TRUE(score({ready(0, 0, 8000, {"급가속 2회"})}, 1000, "2회").ok);
}

// Each term is checked against the screen visible when it was heard: speech that runs on after
// its screen was replaced loses the late terms.
TEST(SyncTest, TermsHeardAfterTheirScreenChangedDoNotMatch) {
  // 거리 is heard at 3000 ms, more than the 1 s tolerance after its screen left at 1500 ms.
  const SyncScore sync =
      score({ready(0, 0, 1500, {"서울숲 배터리 충전 거리"}), ready(1, 1500, 9000, {"설정"})}, 1000,
            "서울숲 배터리 시간 상태 충전 거리");
  ASSERT_EQ(sync.terms.size(), 6U);
  EXPECT_TRUE(sync.terms.front().match.has_value());
  EXPECT_FALSE(sync.terms.back().match.has_value());
}

TEST(SyncTest, EnglishPictureNounsMatchWithoutScreenText) {
  const std::vector<Scene> scenes{with_picture(ready(0, 0, 8000, {"Revenue"}), "chart", 0.30F)};
  const Screens screens = read_screens(scenes);
  const auto en = [](std::string text, std::int64_t t0) {
    const auto len = static_cast<std::int32_t>(text.size());
    return Word{
        .text = text,
        .t_start_ms = t0,
        .t_end_ms = t0 + kWordMs,
        .prob = 1,
        .morphs = {{.form = std::move(text), .tag = "SL", .begin = 0, .end = len}},
    };
  };
  const std::vector<Word> words{en("revenue", 1000), en("charts", 1400), en("sidebar", 1800)};
  const UnitTerms unit{.terms = content_terms(words), .rows = {0, 1, 2}};
  ASSERT_EQ(unit.terms.size(), 3U);
  const std::vector<std::u32string> norms{
      unit.terms.at(0).norm,
      unit.terms.at(1).norm,
      unit.terms.at(2).norm,
  };
  const MatchTable table = build_match_table(norms, screens, kThresholds);
  const SyncScore sync = std::get<SyncScore>(score_unit(
      unit, {.text = "", .t_start_ms = 1000, .t_end_ms = 2200}, table, screens, kThresholds));
  ASSERT_EQ(sync.terms.size(), 3U);
  EXPECT_EQ(sync.terms.at(1).term, "charts");
  EXPECT_EQ(picture_of(sync.terms.at(1)).picture.cls, "chart");
  EXPECT_FALSE(sync.terms.at(2).picture.has_value());
  EXPECT_TRUE(sync.ok);
}

TEST(SyncTest, SamePageToleratesSingleCharacterOcrError) {
  // Scene 0 has a 1-char OCR slip on a repeated block; scene 1 is the same page read cleanly with
  // an extra block, so both scenes must still count as the same page.
  const std::vector<Scene> scenes{
      ready(0, 0, 3000, {"서울숲 배터리 충정", "충전소 속도"}),
      ready(1, 3000, 9000, {"서울숲 배터리 충전", "충전소 속도", "남산 경로"}),
  };
  const SyncScore sync = score(scenes, 1000, "서울숲 배터리 충전 남산 경로");
  EXPECT_TRUE(sync.ok);
}

TEST(SyncTest, FullMatchOnCurrentScreenIsNotOverturnedByTitleElsewhere) {
  constexpr std::int64_t kSplitMs = 4000;
  constexpr std::int64_t kEndMs = 8000;
  Scene current = ready(0, 0, kSplitMs, {"서울숲 배터리 충전"});
  Scene other = ready(1, kSplitMs, kEndMs, {"서울숲 배터리 충전", "일반 본문1", "일반 본문2"});
  // Make the matching block on `other` tall enough to be flagged as a title (3x weight).
  std::get<OcrResult>(other.ocr).blocks.at(0).box.h = 3 * kRowHeight;
  const SyncScore sync = score({std::move(current), std::move(other)}, 1000, "서울숲 배터리 충전");
  EXPECT_TRUE(sync.ok);
}

TEST(SyncTest, VisualMotionWithSyncedSubtitlePassesWithoutUiText) {
  constexpr int kSubX = 460;
  constexpr int kSubY = 980;
  constexpr int kSubW = 1000;
  constexpr int kSubH = 50;
  constexpr std::int64_t kEndMs = 8000;
  constexpr std::int64_t kMotionStartMs = 1200;
  constexpr std::int64_t kMotionEndMs = 1900;
  constexpr float kPeakRatio = 0.05F;
  constexpr Box kActionBox{.x = 100, .y = 100, .w = 200, .h = 200};
  const auto make_scene = [&](std::string subtitle, bool with_motion) {
    Scene s = ready(0, 0, kEndMs, {"정차 중", "잠깐 멈췄어요"});
    std::get<OcrResult>(s.ocr).blocks.push_back({
        .text = std::move(subtitle),
        .confidence = 1,
        .box = {.x = kSubX, .y = kSubY, .w = kSubW, .h = kSubH},
    });
    if (with_motion) {
      s.motions.push_back({
          .t_start_ms = kMotionStartMs,
          .t_end_ms = kMotionEndMs,
          .peak_ratio = kPeakRatio,
          .box = kActionBox,
      });
    }
    return s;
  };
  // Both synced subtitle AND visual motion -> passes even though UI text lacks the action words.
  EXPECT_TRUE(score({make_scene("도착 후에는 점수만 남기지 않습니다", true)}, 1000,
                    "도착 후에는 점수만 남기지 않습니다")
                  .ok);
  // Still screen (no visual motion) -> fails despite matching subtitle.
  EXPECT_FALSE(score({make_scene("도착 후에는 점수만 남기지 않습니다", false)}, 1000,
                     "도착 후에는 점수만 남기지 않습니다")
                   .ok);
  // Visual motion with a mismatched subtitle (out-of-sync narration) -> fails.
  EXPECT_FALSE(
      score({make_scene("남산 경로를 안내해요", true)}, 1000, "도착 후에는 점수만 남기지 않습니다")
          .ok);
}

}  // namespace
}  // namespace democue::compare
