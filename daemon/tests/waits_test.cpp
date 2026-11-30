#include "waits.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <future>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "democue/ocr_worker.h"
#include "democue/protocol/commands.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/state_store.h"
#include "democue/vision.h"
#include "democue_test/schema.h"
#include "fake_clock.h"
#include "live.h"
#include "observe.h"

namespace democue::daemon {
namespace {

// NOLINTBEGIN(readability-magic-numbers): times, geometry and expectations are the test's data

using nlohmann::json;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

constexpr std::int64_t kNever = 30'000;
constexpr proto::WallClock kWall{
    .start = proto::WallTime{milliseconds{1'764'493'200'000}},
    .speed = 1,
};

OcrReady ocr(std::int64_t scene_id, const std::vector<std::string>& texts) {
  OcrReady ready{
      .scene_id = scene_id,
      .keyframe_t_ms = 0,
      .image = cv::Size(1920, 1080),
      .t_ms = 0,
      .latency_ms = std::nullopt,
      .detect_ms = 0,
      .recognize_ms = 0,
      .blocks = {},
  };
  float top = 100;
  for (const std::string& text : texts) {
    ready.blocks.push_back({
        .text = text,
        .confidence = 0.9F,
        .box =
            {
                cv::Point2f{100, top},
                cv::Point2f{400, top},
                cv::Point2f{400, top + 40},
                cv::Point2f{100, top + 40},
            },
    });
    top += 100;
  }
  return ready;
}

std::vector<JournalEvent> scene(std::int64_t scene_id, std::int64_t t_ms) {
  return {SceneStart{.scene_id = scene_id, .t_ms = t_ms}};
}

std::vector<JournalEvent> stable(std::int64_t scene_id, std::int64_t t_ms) {
  return {SceneStable{.scene_id = scene_id, .t_ms = t_ms, .keyframe = {.t_ms = t_ms - 30}}};
}

json data_of(const proto::Reply& reply, const std::string& schema) {
  EXPECT_TRUE(std::holds_alternative<nlohmann::ordered_json>(reply));
  const json data = std::get<nlohmann::ordered_json>(reply);
  EXPECT_TRUE(democue::test::matches_schema(democue::test::load_schema(schema), data));
  return data;
}

proto::WaitChangeArgs until(proto::Condition condition, std::int64_t timeout_ms = 0) {
  return {.condition = std::move(condition), .timeout_ms = timeout_ms};
}

proto::TextAppears appears(const std::string& text) {
  return {
      .text = text,
      .match = proto::MatchMode::kFuzzy,
      .min_similarity = 0.85,
      .region = std::nullopt,
      .pattern = std::nullopt,
  };
}

proto::TextDisappears loading_gone() { return {.text = "로딩", .region = std::nullopt}; }

class WaitTest : public testing::Test {
 protected:
  void SetUp() override {
    apply(scene(0, 0));
    apply(stable(0, 330));
  }
  void apply(const std::vector<JournalEvent>& events) { store_.apply(events, now_ms(), 0); }
  void at(std::int64_t t_ms) { clock_.advance(milliseconds{t_ms} - clock_.now()); }
  [[nodiscard]] std::int64_t now_ms() const { return live().now_ms(); }
  [[nodiscard]] Live live() const { return {.store = store_, .clock = clock_, .wall = kWall}; }
  [[nodiscard]] json change(proto::Condition condition, std::int64_t timeout_ms = 0) const {
    return data_of(wait_change(until(std::move(condition), timeout_ms), live()),
                   "wait-change.json");
  }
  [[nodiscard]] json speech_end(bool require_final, std::int64_t timeout_ms = 0) const {
    return data_of(
        wait_speech_end({.timeout_ms = timeout_ms, .require_final = require_final}, live()),
        "wait-speech-end.json");
  }
  // Runs `f` on its own thread and returns once it waits on the store.
  template <class F>
  std::future<json> parked(F f) const {
    auto result = std::async(std::launch::async, f);
    const auto deadline = steady_clock::now() + milliseconds{kNever};
    while (store_.waiters() == 0 && steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    EXPECT_EQ(store_.waiters(), 1U);
    return result;
  }
  StateStore& store() { return store_; }

 private:
  StateStore store_;
  test::FakeClock clock_;
};

TEST_F(WaitTest, TextAlreadyReadIsSatisfiedAtTheCall) {
  apply({ocr(0, {"주행 요약", "도착했어요"})});
  at(1200);
  const json data = change(appears("도착"));
  EXPECT_TRUE(data.at("satisfied").get<bool>());
  EXPECT_EQ(data.at("at"), (json{{"t_ms", 1200}, {"wall", "2025-11-30T09:00:01.200Z"}}));
  EXPECT_EQ(data.at("scene_id"), 0);
  EXPECT_EQ(data.at("matched"), (json{
                                    {"block_id", "0:1"},
                                    {"text", "도착했어요"},
                                    {"similarity", 1.0},
                                    {"bbox", {100, 200, 300, 40}},
                                }));
  EXPECT_EQ(data.at("last_observed"), nullptr);
}

TEST_F(WaitTest, TextOnScreenBeforeItsOcrTimesOutWithTheSceneAsLastObserved) {
  const json data = change(appears("도착"));
  EXPECT_FALSE(data.at("satisfied").get<bool>());
  EXPECT_EQ(data.at("matched"), nullptr);
  EXPECT_EQ(data.at("last_observed"),
            (json{{"scene_id", 0}, {"ocr_status", "pending"}, {"top_text", json::array()}}));
}

TEST_F(WaitTest, MatchModesAndRegionNarrowTheText) {
  apply({ocr(0, {"주행 요약", "도착했어요"})});
  proto::TextAppears exact = appears("도착");
  exact.match = proto::MatchMode::kExact;
  EXPECT_FALSE(change(exact).at("satisfied").get<bool>());
  exact.text = "도착 했어요";  // normalized text ignores spacing (7.1)
  EXPECT_TRUE(change(exact).at("satisfied").get<bool>());
  proto::TextAppears above = appears("도착");
  above.region = proto::BBox{.x = 0, .y = 0, .w = 1920, .h = 150};
  EXPECT_FALSE(change(above).at("satisfied").get<bool>());
  const json last = change(above).at("last_observed");
  EXPECT_EQ(last.at("ocr_status"), "ready");
  EXPECT_EQ(last.at("top_text"), (json{"주행 요약", "도착했어요"}));
}

TEST_F(WaitTest, ObserveAnswersWhileWaitChangeWaits) {
  auto waiting = parked([this] { return change(appears("도착"), kNever); });
  const proto::Reply observed = observe(
      {.at = std::nullopt, .include_subtitles = false, .min_confidence = 0, .max_blocks = 200},
      store(), now_ms(), kWall);
  data_of(observed, "observe.json");
  EXPECT_EQ(waiting.wait_for(std::chrono::seconds{0}), std::future_status::timeout);
  apply({ocr(0, {"도착했어요"})});
  const json data = waiting.get();
  EXPECT_TRUE(data.at("satisfied").get<bool>());
  EXPECT_EQ(data.at("matched").at("text"), "도착했어요");
}

TEST_F(WaitTest, TextDisappearsOnlyOnceTheOcrOfTheCurrentSceneLacksIt) {
  apply({ocr(0, {"로딩 중"})});
  EXPECT_FALSE(change(loading_gone()).at("satisfied").get<bool>());
  apply(scene(1, 2000));
  EXPECT_FALSE(change(loading_gone()).at("satisfied").get<bool>());
  apply(stable(1, 2400));
  apply({OcrDropped{.scene_id = 1}});
  EXPECT_FALSE(change(loading_gone()).at("satisfied").get<bool>());
  apply(scene(2, 3000));
  apply(stable(2, 3400));
  apply({ocr(2, {"도착했어요"})});
  const json gone = change(loading_gone());
  EXPECT_TRUE(gone.at("satisfied").get<bool>());
  EXPECT_EQ(gone.at("scene_id"), 2);
  EXPECT_EQ(gone.at("matched"), nullptr);
}

TEST_F(WaitTest, SceneChangeCountsFromTheCallOrTheGivenScene) {
  apply(scene(1, 2000));
  EXPECT_FALSE(change(proto::SceneChange{}).at("satisfied").get<bool>());
  EXPECT_TRUE(change(proto::SceneChange{.after_scene = 0}).at("satisfied").get<bool>());
  auto waiting = parked([this] { return change(proto::SceneChange{}, kNever); });
  apply(scene(2, 3000));
  const json data = waiting.get();
  EXPECT_TRUE(data.at("satisfied").get<bool>());
  EXPECT_EQ(data.at("scene_id"), 2);
}

TEST_F(WaitTest, RegionChangeIsANewSceneAfterTheCall) {
  const proto::RegionChange region{
      .region = {.x = 0, .y = 0, .w = 100, .h = 100},
      .min_area_ratio = 0.1,
  };
  EXPECT_FALSE(change(region).at("satisfied").get<bool>());
  auto waiting = parked([&] { return change(region, kNever); });
  apply(scene(1, 2000));
  const json data = waiting.get();
  EXPECT_TRUE(data.at("satisfied").get<bool>());
  EXPECT_EQ(data.at("scene_id"), 1);
  EXPECT_EQ(data.at("matched"), nullptr);
}

TEST_F(WaitTest, StableHoldsForMsAfterTheSceneWentStillAndWaitsForItsOcr) {
  // Stable at 330 ms after stable_ms of stillness: still since 30 ms, so 500 ms of it at 530.
  at(529);
  EXPECT_FALSE(
      change(proto::Stable{.for_ms = 500, .require_ocr = false}).at("satisfied").get<bool>());
  at(530);
  EXPECT_TRUE(
      change(proto::Stable{.for_ms = 500, .require_ocr = false}).at("satisfied").get<bool>());
  EXPECT_FALSE(
      change(proto::Stable{.for_ms = 500, .require_ocr = true}).at("satisfied").get<bool>());
  apply({ocr(0, {"도착했어요"})});
  EXPECT_TRUE(
      change(proto::Stable{.for_ms = 500, .require_ocr = true}).at("satisfied").get<bool>());
  apply(scene(1, 600));
  EXPECT_FALSE(
      change(proto::Stable{.for_ms = 0, .require_ocr = false}).at("satisfied").get<bool>());
}

// The wait ends at the computed time without any store change.
TEST(StableWaitTest, WakesWhenTheSceneHasBeenStillLongEnough) {
  const SteadySessionClock clock;
  StateStore store;
  store.apply(scene(0, 0), 0, 0);
  store.apply(stable(0, kSceneThresholds.stable_ms), 0, 0);
  const Live live{.store = store, .clock = clock, .wall = kWall};
  const json data =
      data_of(wait_change(until(proto::Stable{.for_ms = 200, .require_ocr = false}, kNever), live),
              "wait-change.json");
  EXPECT_TRUE(data.at("satisfied").get<bool>());
  EXPECT_GE(data.at("at").at("t_ms").get<std::int64_t>(), 200);
  EXPECT_LT(data.at("elapsed_ms").get<std::int64_t>(), kNever);
}

TEST_F(WaitTest, AClosedStoreEndsTheWaitUnsatisfied) {
  auto waiting = parked([this] { return change(appears("도착"), kNever); });
  store().close(std::nullopt);
  const json data = waiting.get();
  EXPECT_FALSE(data.at("satisfied").get<bool>());
  EXPECT_LT(data.at("elapsed_ms").get<std::int64_t>(), kNever);
}

Utterance final(std::int64_t id, std::int64_t t_start_ms, const std::string& text) {
  return {
      .utterance_id = id,
      .t_start_ms = t_start_ms,
      .t_end_ms = t_start_ms + 1000,
      .text = text,
      .words = {},
      .avg_prob = 0.9F,
      .degraded = false,
      .final = FinalInfo{.asr_latency_ms = 420, .decode_ms = 300},
  };
}

TEST_F(WaitTest, NoSpeechAtTheCallEndsAtOnceWithTheLastFinal) {
  const json none = speech_end(true);
  EXPECT_TRUE(none.at("ended").get<bool>());
  EXPECT_FALSE(none.at("was_speaking").get<bool>());
  EXPECT_EQ(none.at("utterance"), nullptr);
  apply({
      SpeechStarted{.utterance_id = 0, .t_ms = 500},
      SpeechEnded{.utterance_id = 0, .t_ms = 1500},
      final(0, 500, "도착했어요"),
  });
  const json data = speech_end(true);
  EXPECT_TRUE(data.at("ended").get<bool>());
  EXPECT_FALSE(data.at("was_speaking").get<bool>());
  EXPECT_EQ(data.at("utterance"),
            (json{
                {"utterance_id", 0},
                {"text", "도착했어요"},
                {"start", {{"t_ms", 500}, {"wall", "2025-11-30T09:00:00.500Z"}}},
                {"end", {{"t_ms", 1500}, {"wall", "2025-11-30T09:00:01.500Z"}}},
                {"status", "final"},
                {"asr_latency_ms", 420},
            }));
}

TEST_F(WaitTest, SpeechEndsWithTheFinalOfTheLastUtterance) {
  apply({final(0, 0, "출발"), SpeechStarted{.utterance_id = 1, .t_ms = 2000}});
  EXPECT_FALSE(speech_end(true).at("ended").get<bool>());
  apply({SpeechEnded{.utterance_id = 1, .t_ms = 3000}});
  const json decoding = speech_end(true);
  EXPECT_FALSE(decoding.at("ended").get<bool>());
  EXPECT_TRUE(decoding.at("was_speaking").get<bool>());
  EXPECT_EQ(decoding.at("utterance").at("utterance_id"), 0);
  auto waiting = parked([this] { return speech_end(true, kNever); });
  apply({final(1, 2000, "도착했어요")});
  const json data = waiting.get();
  EXPECT_TRUE(data.at("ended").get<bool>());
  EXPECT_TRUE(data.at("was_speaking").get<bool>());
  EXPECT_EQ(data.at("utterance").at("utterance_id"), 1);
}

// Continuous narration: the next sentence starts before the previous one's final is decoded. The
// wait is for the utterance open at the call (8.7), not for a moment of total silence.
TEST_F(WaitTest, SpeechEndsWithTheOpenUtterancesFinalEvenWhenTheNextHasStarted) {
  apply({SpeechStarted{.utterance_id = 0, .t_ms = 500}});
  auto waiting = parked([this] { return speech_end(true, kNever); });
  apply({
      SpeechEnded{.utterance_id = 0, .t_ms = 1500},
      SpeechStarted{.utterance_id = 1, .t_ms = 1900},
  });
  apply({final(0, 500, "도착했어요")});
  const json data = waiting.get();
  EXPECT_TRUE(data.at("ended").get<bool>());
  EXPECT_TRUE(data.at("was_speaking").get<bool>());
  EXPECT_EQ(data.at("utterance").at("utterance_id"), 0);
}

TEST_F(WaitTest, WithoutRequireFinalTheVadEndIsEnoughAndThePartialIsTheUtterance) {
  apply({SpeechStarted{.utterance_id = 0, .t_ms = 500}});
  EXPECT_FALSE(speech_end(false).at("ended").get<bool>());
  const Utterance partial{
      .utterance_id = 0,
      .t_start_ms = 500,
      .t_end_ms = 1200,
      .text = "도착",
      .words = {},
      .avg_prob = 0.9F,
      .degraded = false,
      .final = std::nullopt,
  };
  apply({partial, SpeechEnded{.utterance_id = 0, .t_ms = 1500}});
  const json data = speech_end(false);
  EXPECT_TRUE(data.at("ended").get<bool>());
  EXPECT_FALSE(data.at("was_speaking").get<bool>());
  EXPECT_EQ(data.at("utterance").at("status"), "partial");
  EXPECT_EQ(data.at("utterance").at("asr_latency_ms"), nullptr);
}

// NOLINTEND(readability-magic-numbers)

}  // namespace
}  // namespace democue::daemon
