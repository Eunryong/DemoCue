#include "check.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <iterator>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr_worker.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/shared/report_names.h"
#include "democue/speech.h"
#include "democue/state_store.h"
#include "democue/vision.h"
#include "democue_test/kiwi_morphs.h"
#include "democue_test/schema.h"
#include "fake_clock.h"
#include "live.h"
#include "log_files.h"

namespace democue::daemon {
namespace {

// NOLINTBEGIN(readability-magic-numbers): times, geometry and expectations are the test's data

using nlohmann::json;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr proto::WallClock kWall{
    .start = proto::WallTime{milliseconds{1'764'493'200'000}},
    .speed = 2,
};

// Scene 0 from 0 ms shows the arrival screen, read by OCR.
std::vector<JournalEvent> arrival_screen() {
  OcrReady ready{
      .scene_id = 0,
      .keyframe_t_ms = 300,
      .image = cv::Size(1920, 1080),
      .t_ms = 900,
      .latency_ms = std::nullopt,
      .detect_ms = 0,
      .recognize_ms = 0,
      .blocks = {},
  };
  for (const auto& [text, top] :
       {std::pair{"도착했어요", 100.0F}, std::pair{"점수 90점", 300.0F}}) {
    ready.blocks.push_back({
        .text = text,
        .confidence = 0.9F,
        .box =
            {
                cv::Point2f{100, top},
                cv::Point2f{600, top},
                cv::Point2f{600, top + 60},
                cv::Point2f{100, top + 60},
            },
    });
  }
  return {
      SceneStart{.scene_id = 0, .t_ms = 0},
      SceneStable{.scene_id = 0, .t_ms = 330, .keyframe = {.t_ms = 300}},
      ready,
  };
}

// A final whose words share its span evenly.
Utterance heard(std::int64_t id, std::int64_t t_start_ms, std::int64_t t_end_ms,
                const std::string& text) {
  Utterance u{
      .utterance_id = id,
      .t_start_ms = t_start_ms,
      .t_end_ms = t_end_ms,
      .text = text,
      .words = {},
      .avg_prob = 0.9F,
      .degraded = false,
      .final = FinalInfo{.asr_latency_ms = 400, .decode_ms = 300},
  };
  const std::vector<std::string> words = compare::split_words(text);
  const std::int64_t step = (t_end_ms - t_start_ms) / std::ssize(words);
  for (std::int64_t i = 0; i < std::ssize(words); ++i) {
    const std::int64_t start = t_start_ms + (i * step);
    u.words.push_back({
        .text = words.at(i),
        .t_start_ms = start,
        .t_end_ms = start + step,
        .prob = 0.9F,
        .morphs = democue::test::kiwi_morphs(words.at(i)),
    });
  }
  return u;
}

proto::CheckArgs asked(const std::string& text, std::int64_t start_ms,
                       std::optional<std::int64_t> end_ms, Hint hint = Hint::kAuto) {
  return {
      .text = text,
      .start = proto::SessionMs{start_ms},
      .end = end_ms ? std::optional<proto::TimeArg>(proto::SessionMs{*end_ms}) : std::nullopt,
      .hint = hint,
      .wait_final_ms = 0,
  };
}

class CheckTest : public testing::Test {
 protected:
  explicit CheckTest(milliseconds retention = kRetention) : store_(retention) {}

  void SetUp() override { apply(arrival_screen()); }
  void apply(const std::vector<JournalEvent>& events) { store_.apply(events, live().now_ms(), 0); }
  void at(std::int64_t media_ms) {
    clock_.advance(std::chrono::duration_cast<SessionTime>(milliseconds{media_ms} / kWall.speed) -
                   clock_.now());
  }
  [[nodiscard]] Live live() const { return {.store = store_, .clock = clock_, .wall = kWall}; }
  proto::Reply reply_to(const proto::CheckArgs& args) { return check(args, live(), intents_); }
  json data_of(const proto::CheckArgs& args) {
    const proto::Reply reply = reply_to(args);
    EXPECT_TRUE(std::holds_alternative<nlohmann::ordered_json>(reply));
    const json data = std::get<nlohmann::ordered_json>(reply);
    EXPECT_TRUE(democue::test::matches_schema(democue::test::load_schema("check.json"), data));
    return data;
  }
  // The intents.jsonl lines T7 would have written by now.
  std::vector<std::string> journaled() {
    log_.write_events();
    return test::read_lines(dir_.path() / "intents.jsonl");
  }
  [[nodiscard]] const StateStore& store() const { return store_; }
  void close_log() { log_.close(); }

 private:
  test::TempDir dir_;
  PipelineMetrics metrics_;
  SessionLog log_{dir_.path(), metrics_, Backpressure::kDropOldest};
  StateStore store_;
  test::FakeClock clock_;
  IntentBook intents_{log_};
};

TEST_F(CheckTest, AnIntentHeardAndShownIsFinalAndJournaledOnce) {
  at(10'000);
  apply({heard(0, 1000, 2500, "도착 점수")});
  const json data = data_of(asked("도착 점수", 900, 2600));
  EXPECT_EQ(data.at("check_id"), 1);
  EXPECT_EQ(data.at("intent_id"), 1);
  EXPECT_EQ(data.at("status"), "final");
  EXPECT_EQ(data.at("retry_after_ms"), nullptr);
  EXPECT_EQ(data.at("speech").at("heard_text"), "도착 점수");
  EXPECT_EQ(data.at("speech").at("delay_ms"), 100);
  EXPECT_TRUE(data.at("speech").at("fidelity_ok").get<bool>());
  EXPECT_EQ(data.at("speech").at("actual_start"),
            (json{{"t_ms", 1000}, {"wall", "2025-11-30T09:00:00.500Z"}}));
  EXPECT_TRUE(data.at("screen").at("sync_ok").get<bool>());
  EXPECT_EQ(data.at("screen").at("best_scene_id"), 0);
  EXPECT_EQ(data.at("cause"), "none");
  EXPECT_EQ(journaled(),
            (std::vector<std::string>{
                R"({"event":"intent","intent_id":1,"text":"도착 점수","t_start_ms":900,)"
                R"("t_end_ms":2600,"hint":"auto"})",
            }));
}

// A check that reaches the session after stop closed its log could not be journaled.
TEST_F(CheckTest, AnIntentAfterTheLogClosedIsRefusedAndNotJournaled) {
  at(10'000);
  close_log();
  const proto::Reply reply = reply_to(asked("도착 점수", 900, 2600));
  ASSERT_TRUE(std::holds_alternative<proto::Error>(reply));
  EXPECT_EQ(std::get<proto::Error>(reply).code, proto::ErrorCode::kSessionNotStarted);
  EXPECT_TRUE(journaled().empty());
}

TEST_F(CheckTest, ARepeatIsTheSameIntentAndOnlyAChangeIsJournaled) {
  at(10'000);
  EXPECT_EQ(data_of(asked("도착 했어요", 900, std::nullopt)).at("intent_id"), 1);
  const json again = data_of(asked("도착했어요", 900, std::nullopt));
  EXPECT_EQ(again.at("check_id"), 2);
  EXPECT_EQ(again.at("intent_id"), 1);
  EXPECT_EQ(journaled().size(), 1U);
  const json ended = data_of(asked("도착했어요", 900, 2600, Hint::kNone));
  EXPECT_EQ(ended.at("intent_id"), 1);
  EXPECT_EQ(ended.at("screen").at("not_comparable_reason"), "intro_hint");
  data_of(asked("도착했어요", 900, std::nullopt, Hint::kNone));  // keeps the end
  const auto lines = journaled();
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(lines.at(1), R"({"event":"intent","intent_id":1,"text":"도착 했어요","t_start_ms":900,)"
                         R"("t_end_ms":2600,"hint":"none"})");
  EXPECT_EQ(data_of(asked("도착했어요", 3000, 4000)).at("intent_id"), 2);
}

TEST_F(CheckTest, AWindowThatClosedWithoutSpeechIsNoSpeech) {
  at(10'000);
  const json data = data_of(asked("출발합니다", 1000, 2000));
  EXPECT_EQ(data.at("status"), "no_speech");
  EXPECT_EQ(data.at("retry_after_ms"), nullptr);
  EXPECT_EQ(data.at("speech").at("heard_text"), nullptr);
}

TEST_F(CheckTest, OpenSpeechIsPendingWithARetryInWallTime) {
  at(5000);
  apply({SpeechStarted{.utterance_id = 0, .t_ms = 1000}});
  const json data = data_of(asked("도착했어요", 900, 2600));
  EXPECT_EQ(data.at("status"), "pending");
  EXPECT_EQ(data.at("retry_after_ms"), 250);  // the segmenter's 500 ms end silence, at speed 2
  EXPECT_EQ(data_of(asked("도착했어요", 20'000, std::nullopt)).at("status"), "pending");
}

TEST_F(CheckTest, WaitFinalMsAnswersOnceTheFinalArrives) {
  at(5000);
  apply({SpeechStarted{.utterance_id = 0, .t_ms = 1000}});
  proto::CheckArgs args = asked("도착했어요", 900, 2600);
  args.wait_final_ms = 10'000;
  auto waiting = std::async(std::launch::async, [&] { return data_of(args); });
  const auto deadline = steady_clock::now() + std::chrono::seconds{30};
  while (store().waiters() == 0 && steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  apply({SpeechEnded{.utterance_id = 0, .t_ms = 2500}, heard(0, 1000, 2500, "도착했어요")});
  const json data = waiting.get();
  EXPECT_EQ(data.at("status"), "final");
  EXPECT_EQ(data.at("speech").at("heard_text"), "도착했어요");
}

std::string code(const proto::Reply& reply) {
  EXPECT_TRUE(std::holds_alternative<proto::Error>(reply));
  return std::string(proto::info(std::get<proto::Error>(reply).code).name);
}

TEST_F(CheckTest, AnEndBeforeTheStartOrASpanOver60sIsInvalidAndNotJournaled) {
  at(10'000);
  const proto::Reply backwards = reply_to(asked("도착", 5000, 1000));
  EXPECT_EQ(code(backwards), "INVALID_ARGUMENT");
  EXPECT_EQ(std::get<proto::Error>(backwards).details.at("flags"), (json{"--start", "--end"}));
  EXPECT_EQ(code(reply_to(asked("도착", 1000, 61'001))), "INVALID_ARGUMENT");
  EXPECT_EQ(journaled(), std::vector<std::string>{});
}

class ShortRetentionCheckTest : public CheckTest {
 protected:
  ShortRetentionCheckTest() : CheckTest(milliseconds{1000}) {}
};

TEST_F(ShortRetentionCheckTest, AStartWhoseWindowMemoryNoLongerKeepsIsRangeEvicted) {
  at(10'000);
  apply({});  // trims to the last 1000 ms
  const proto::Reply evicted = reply_to(asked("도착", 10'500, 11'000));
  EXPECT_EQ(code(evicted), "RANGE_EVICTED");
  EXPECT_EQ(std::get<proto::Error>(evicted).details.at("retained_from_ms"), 9000);
  EXPECT_EQ(journaled(), std::vector<std::string>{});
  EXPECT_EQ(data_of(asked("도착", 11'000, 12'000)).at("status"), "pending");  // ahead of now
}

// NOLINTEND(readability-magic-numbers)

}  // namespace
}  // namespace democue::daemon
