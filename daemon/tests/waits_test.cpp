#include "waits.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <future>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "democue/protocol/envelope.h"
#include "democue/protocol/time.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/state_store.h"
#include "democue/vision.h"
#include "democue_test/schema.h"
#include "fake_clock.h"
#include "live.h"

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

json data_of(const proto::Reply& reply, const std::string& schema) {
  EXPECT_TRUE(std::holds_alternative<nlohmann::ordered_json>(reply));
  const json data = std::get<nlohmann::ordered_json>(reply);
  EXPECT_TRUE(democue::test::matches_schema(democue::test::load_schema(schema), data));
  return data;
}

class WaitTest : public testing::Test {
 protected:
  void SetUp() override { apply({SceneStart{.scene_id = 0, .t_ms = 0}}); }
  void apply(const std::vector<JournalEvent>& events) { store_.apply(events, now_ms(), 0); }
  [[nodiscard]] std::int64_t now_ms() const { return live().now_ms(); }
  [[nodiscard]] Live live() const { return {.store = store_, .clock = clock_, .wall = kWall}; }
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

 private:
  StateStore store_;
  test::FakeClock clock_;
};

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
