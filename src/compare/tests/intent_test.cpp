#include <gtest/gtest.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/shared/report_names.h"
#include "test_snapshot.h"

namespace democue::compare {
namespace {

using test::final_at;
using test::heard_of;
using test::ready;
using test::speech_of;
using test::sync_of;
using test::unmatched;

// design.md 8.5 example: the intent spans 10.0-13.0 s, the TTS starts 350 ms late and its five
// words end at 12.35 s, over the driving screen (scene 44) that has played since 5.2 s. Its
// comparison window closes at 13.0 s + T_late 5 s = 18.0 s.
constexpr std::string_view kArrival = "도착 후에는 점수만 남기지 않습니다";
constexpr std::int64_t kArrivalIntentId = 18;
constexpr std::int64_t kArrivalUtteranceId = 7;
constexpr std::int64_t kIntentStartMs = 10000;
constexpr std::int64_t kIntentEndMs = 13000;
constexpr std::int64_t kHeardStartMs = 10350;
constexpr std::int64_t kDrivingSceneId = 44;
constexpr std::int64_t kDrivingStartMs = 5200;
constexpr std::int64_t kSessionEndMs = 20000;

TimedIntent arrival_intent() {
  return {
      .intent_id = kArrivalIntentId,
      .text = std::string(kArrival),
      .t_start_ms = kIntentStartMs,
      .t_end_ms = kIntentEndMs,
      .hint = Hint::kAuto,
  };
}

Scene driving(std::int64_t t1 = kSessionEndMs) {
  return ready(kDrivingSceneId, kDrivingStartMs, t1,
               {"정차 중", "잠깐 멈췄어요", "아직 미정", "가는 길"});
}

Scene unread(std::int64_t id, std::int64_t t0) {
  return {.scene_id = id, .t_start_ms = t0, .t_end_ms = kSessionEndMs, .ocr = NoOcr::kUnstable};
}

Snapshot arrival_snapshot() {
  return {
      .scenes = {driving()},
      .finals = {final_at(kHeardStartMs, kArrival, kArrivalUtteranceId)},
  };
}

const IntentTiming& timing_of(const NarrationCheck& check) {
  return std::get<IntentTiming>(speech_of(check).unit);
}

const NarrationCheck& of_intent(const Report& report, std::int64_t intent_id) {
  const auto it = std::ranges::find_if(
      report.checks, [&](const NarrationCheck& c) { return timing_of(c).intent_id == intent_id; });
  assert(it != report.checks.end());
  return *it;
}

NarrationCheck check_at(const Snapshot& snapshot, const TimedIntent& intent, std::int64_t now) {
  const Report report =
      analyze(snapshot, TimedIntents{.intents = {intent}, .now_ms = now}, kThresholds);
  assert(report.checks.size() == 1);
  return report.checks.front();
}

LiveState at(std::int64_t now_ms, bool speech_open = false,
             std::span<const std::int64_t> ocr_pending_scenes = {}) {
  return {.now_ms = now_ms, .speech_open = speech_open, .ocr_pending_scenes = ocr_pending_scenes};
}

CheckStatus status_at(const Snapshot& snapshot, const TimedIntent& intent, const LiveState& live) {
  return check_status(snapshot, intent, check_at(snapshot, intent, live.now_ms), live, kThresholds);
}

// The session shows the arrival words nowhere, so the mismatch is off_screen (analyze_test has
// the content case).
TEST(IntentUnitTest, ArrivalIntentHeardAsSaidOverTheDrivingScreenIsOffScreen) {
  const NarrationCheck check = check_at(arrival_snapshot(), arrival_intent(), 15100);
  EXPECT_EQ(timing_of(check).intent_id, kArrivalIntentId);
  EXPECT_EQ(timing_of(check).delay_ms, std::optional<std::int64_t>(350));
  EXPECT_FALSE(timing_of(check).overlap.has_value());
  EXPECT_EQ(speech_of(check).alignment.coverage, 1.0);
  EXPECT_EQ(speech_of(check).alignment.substituted, 0);
  EXPECT_TRUE(speech_of(check).ok);
  EXPECT_EQ(heard_of(check).text, kArrival);
  const SyncScore& sync = sync_of(check);
  EXPECT_EQ(sync.score, 0.0);
  EXPECT_EQ(unmatched(sync), (std::vector<std::string>{"도착", "점수", "남기지"}));
  EXPECT_EQ(sync.scene_id, std::optional<std::int64_t>(kDrivingSceneId));
  EXPECT_EQ(check.cause, Cause::kOffScreen);
}

// design.md 8.5 "TTS 오독", with a word T_word 0.8 tells apart.
TEST(IntentUnitTest, WordTheTtsSaidWrongIsSubstitutedAndBlamesTheTts) {
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 8000, {"오늘의 운전", "급가속 2회"})},
      .finals = {final_at(1000, "급제동이 2회 감지됐어요")},
  };
  const TimedIntent intent{
      .intent_id = 1,
      .text = "급가속이 2회 감지됐어요",
      .t_start_ms = 1000,
      .t_end_ms = 3000,
      .hint = Hint::kAuto,
  };
  const NarrationCheck check = check_at(snapshot, intent, 9000);
  const std::vector<WordDiff>& diffs = speech_of(check).alignment.diffs;
  const auto substituted = std::ranges::find(diffs, DiffKind::kSubstituted, &WordDiff::kind);
  ASSERT_NE(substituted, diffs.end());
  EXPECT_EQ(substituted->intended, "급가속이");
  EXPECT_EQ(substituted->heard, "급제동이");
  EXPECT_FALSE(speech_of(check).ok);
  EXPECT_EQ(check.cause, Cause::kTts);
}

// design.md 7.5 #1: comparison 1 still runs, comparison 2 does not.
TEST(IntentUnitTest, HintNoneIsAnIntroAndNotScored) {
  TimedIntent intent = arrival_intent();
  intent.hint = Hint::kNone;
  const NarrationCheck check = check_at(arrival_snapshot(), intent, 15100);
  EXPECT_EQ(std::get<NotComparable>(check.screen), NotComparable::kIntroHint);
  EXPECT_EQ(speech_of(check).alignment.coverage, 1.0);
  EXPECT_EQ(check.cause, Cause::kNone);
}

TEST(IntentUnitTest, LateStartIsTheDelayFromTheIntentStart) {
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 20000, {"급가속 알림"})},
      .finals = {final_at(13000, "급가속 알림이 떠요")},
  };
  const TimedIntent intent{
      .intent_id = 2,
      .text = "급가속 알림이 떠요",
      .t_start_ms = 10000,
      .t_end_ms = 12000,
      .hint = Hint::kAuto,
  };
  const NarrationCheck check = check_at(snapshot, intent, 20000);
  EXPECT_EQ(timing_of(check).delay_ms, std::optional<std::int64_t>(3000));
  EXPECT_EQ(check.t_ms, 13000);
  EXPECT_EQ(check.cause, Cause::kNone);
}

// Two intents claim the one time the sentence was said (0.5-1.7 s, utterance 7); a third intent
// far away overlaps nothing.
TEST(IntentUnitTest, IntentsAlignedToTheSameSpeechReportTheOverlap) {
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 20000, {"쉼터 추천", "급가속 알림"})},
      .finals = {final_at(500, "쉼터를 추천해 드려요", 7), final_at(8000, "급가속 알림이 떠요", 8)},
  };
  const std::vector<TimedIntent> intents{
      {.intent_id = 1, .text = "쉼터를 추천해 드려요", .t_start_ms = 0, .t_end_ms = 2000},
      {.intent_id = 2, .text = "쉼터를 추천해 드려요", .t_start_ms = 1000, .t_end_ms = 3000},
      {.intent_id = 3, .text = "급가속 알림이 떠요", .t_start_ms = 8000, .t_end_ms = 10000},
  };
  const Report report =
      analyze(snapshot, TimedIntents{.intents = intents, .now_ms = 20000}, kThresholds);
  for (const std::int64_t id : {1, 2}) {
    const std::optional<Overlap>& overlap = timing_of(of_intent(report, id)).overlap;
    ASSERT_TRUE(overlap.has_value()) << id;
    EXPECT_EQ(overlap.value_or(Overlap{}).with_utterance_id, 7) << id;
    EXPECT_EQ(overlap.value_or(Overlap{}).overlap_ms, 1200) << id;
  }
  EXPECT_FALSE(timing_of(of_intent(report, 3)).overlap.has_value());
}

TEST(IntentUnitTest, BackToBackSentencesInOneFinalDoNotOverlap) {
  const Snapshot snapshot{
      .scenes = {ready(0, 0, 20000, {"목적지 입력", "추천 경로"})},
      .finals = {final_at(0, "검색창에 목적지를 입력해요. 추천 경로가 바로 나와요.", 3)},
  };
  const std::vector<TimedIntent> intents{
      {.intent_id = 1, .text = "검색창에 목적지를 입력해요.", .t_start_ms = 0, .t_end_ms = 1600},
      {.intent_id = 2, .text = "추천 경로가 바로 나와요.", .t_start_ms = 1200, .t_end_ms = 2800},
  };
  const Report report =
      analyze(snapshot, TimedIntents{.intents = intents, .now_ms = 20000}, kThresholds);
  for (const std::int64_t id : {1, 2}) {
    EXPECT_EQ(speech_of(of_intent(report, id)).alignment.coverage, 1.0) << id;
    EXPECT_FALSE(timing_of(of_intent(report, id)).overlap.has_value()) << id;
  }
}

// The 8.5 example answers final: heard in full, ended over 1 s ago, nothing open or pending.
TEST(CheckStatusTest, HeardInFullAndSettledIsFinal) {
  const CheckStatus s = status_at(arrival_snapshot(), arrival_intent(), at(15100));
  EXPECT_EQ(s.maturity, Maturity::kFinal);
  EXPECT_FALSE(s.retry_after_ms.has_value());
}

TEST(CheckStatusTest, IntentWithoutAnEndIsPending) {
  TimedIntent intent = arrival_intent();
  intent.t_end_ms = std::nullopt;
  const CheckStatus s = status_at(arrival_snapshot(), intent, at(15100));
  EXPECT_EQ(s.maturity, Maturity::kPending);
  EXPECT_EQ(s.retry_after_ms, std::optional<std::int64_t>(500));
}

TEST(CheckStatusTest, OpenSpeechIsPendingOnlyWhileTheWindowIsOpen) {
  const CheckStatus open = status_at(arrival_snapshot(), arrival_intent(), at(15100, true));
  EXPECT_EQ(open.maturity, Maturity::kPending);
  EXPECT_EQ(open.retry_after_ms, std::optional<std::int64_t>(500));
  const CheckStatus closed = status_at(arrival_snapshot(), arrival_intent(), at(18000, true));
  EXPECT_EQ(closed.maturity, Maturity::kFinal);
}

TEST(CheckStatusTest, NothingHeardIsPendingUntilTheWindowClosesThenNoSpeech) {
  const Snapshot silent{.scenes = {driving()}, .finals = {}};
  const CheckStatus open = status_at(silent, arrival_intent(), at(14000));
  EXPECT_EQ(open.maturity, Maturity::kPending);
  EXPECT_EQ(open.retry_after_ms, std::optional<std::int64_t>(4000));
  const CheckStatus closed = status_at(silent, arrival_intent(), at(18000));
  EXPECT_EQ(closed.maturity, Maturity::kNoSpeech);
  EXPECT_FALSE(closed.retry_after_ms.has_value());
}

// Speech in the window that is not the intent is a TTS problem to report, not silence.
TEST(CheckStatusTest, OtherSpeechInTheClosedWindowIsFinalNotNoSpeech) {
  const Snapshot snapshot{.scenes = {driving()}, .finals = {final_at(10500, "설정 화면 밝기를")}};
  const CheckStatus s = status_at(snapshot, arrival_intent(), at(18000));
  EXPECT_EQ(s.maturity, Maturity::kFinal);
}

// The scene after the heard span is not known until the comparison 2 window (1 s) has passed.
TEST(CheckStatusTest, SpeechEndedUnderASecondAgoIsPending) {
  const CheckStatus s = status_at(arrival_snapshot(), arrival_intent(), at(12800));
  EXPECT_EQ(s.maturity, Maturity::kPending);
  EXPECT_EQ(s.retry_after_ms, std::optional<std::int64_t>(550));
}

TEST(CheckStatusTest, PendingOcrInsideTheScreenWindowIsPending) {
  const Snapshot snapshot{
      .scenes = {driving(12000), unread(45, 12000)},
      .finals = {final_at(kHeardStartMs, kArrival, kArrivalUtteranceId)},
  };
  const std::vector<std::int64_t> pending{45};
  const CheckStatus s = status_at(snapshot, arrival_intent(), at(15100, false, pending));
  EXPECT_EQ(s.maturity, Maturity::kPending);
  EXPECT_EQ(s.retry_after_ms, std::optional<std::int64_t>(250));
}

// The heard span ends at 12.35 s, so its screen window ends at 13.35 s.
TEST(CheckStatusTest, PendingOcrAfterTheScreenWindowIsFinal) {
  const Snapshot snapshot{
      .scenes = {driving(14000), unread(45, 14000)},
      .finals = {final_at(kHeardStartMs, kArrival, kArrivalUtteranceId)},
  };
  const std::vector<std::int64_t> pending{45};
  const CheckStatus s = status_at(snapshot, arrival_intent(), at(15100, false, pending));
  EXPECT_EQ(s.maturity, Maturity::kFinal);
}

TEST(CheckStatusTest, RetryIsTheSoonestReasonToChange) {
  const Snapshot snapshot{
      .scenes = {driving(12000), unread(45, 12000)},
      .finals = {final_at(kHeardStartMs, kArrival, kArrivalUtteranceId)},
  };
  const std::vector<std::int64_t> pending{45};
  const CheckStatus s = status_at(snapshot, arrival_intent(), at(15100, true, pending));
  EXPECT_EQ(s.maturity, Maturity::kPending);
  EXPECT_EQ(s.retry_after_ms, std::optional<std::int64_t>(250));
}

}  // namespace
}  // namespace democue::compare
