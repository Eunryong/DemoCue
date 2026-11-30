#include "observe.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "democue/ocr.h"
#include "democue/ocr_worker.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/session_log.h"
#include "democue/shared/log_names.h"
#include "democue/state_store.h"
#include "democue/vision.h"
#include "democue_test/schema.h"

namespace democue::daemon {
namespace {

// NOLINTBEGIN(readability-magic-numbers): times, geometry and expectations are the test's data

using nlohmann::json;

constexpr std::int64_t kNow = 5000;
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
constexpr proto::WallClock kWall{
    .start = proto::WallTime{std::chrono::milliseconds{1'764'493'200'000}},
    .speed = 2,
};

OcrBlock block(const std::string& text, int x, int y, int w, int h, float confidence = 0.9F) {
  const auto fx = static_cast<float>(x);
  const auto fy = static_cast<float>(y);
  const auto right = static_cast<float>(x + w);
  const auto bottom = static_cast<float>(y + h);
  return {
      .text = text,
      .confidence = confidence,
      .box =
          {
              cv::Point2f{fx, fy},
              cv::Point2f{right, fy},
              cv::Point2f{right, bottom},
              cv::Point2f{fx, bottom},
          },
  };
}

// Scene 0 (0-4 s) is read: two exclusive state labels on one line, a subtitle and a blurred
// block. Scene 1 (from 4 s) is stable and waits for OCR.
std::vector<JournalEvent> session_events() {
  constexpr float kBlurred = 0.3F;
  return {
      SceneStart{.scene_id = 0, .t_ms = 0},
      SceneStable{.scene_id = 0, .t_ms = 330, .keyframe = {.t_ms = 300}},
      OcrReady{
          .scene_id = 0,
          .keyframe_t_ms = 300,
          .image = cv::Size(kWidth, kHeight),
          .t_ms = 900,
          .latency_ms = std::nullopt,
          .detect_ms = 0,
          .recognize_ms = 0,
          .blocks =
              {
                  block("• 도착", 459, 186, 59, 24),
                  block("• 주행 중", 558, 185, 77, 26),
                  block("도착 화면이에요", 660, 1000, 600, 40),
                  block("흐림", 80, 400, 100, 40, kBlurred),
              },
      },
      SceneStart{.scene_id = 1, .t_ms = 4000, .transition = Transition::kCut},
      SceneStable{.scene_id = 1, .t_ms = 4400, .keyframe = {.t_ms = 4300}},
  };
}

proto::ObserveArgs args(std::optional<proto::TimeArg> at = std::nullopt) {
  return {.at = at, .include_subtitles = false, .min_confidence = 0, .max_blocks = 200};
}

json data_of(const proto::Reply& reply) {
  EXPECT_TRUE(std::holds_alternative<nlohmann::ordered_json>(reply));
  const json data = std::get<nlohmann::ordered_json>(reply);
  EXPECT_TRUE(democue::test::matches_schema(democue::test::load_schema("observe.json"), data));
  return data;
}

std::vector<std::string> texts(const json& data) {
  std::vector<std::string> out;
  for (const json& b : data.at("text_blocks")) {
    out.push_back(b.at("text"));
  }
  return out;
}

class ObserveTest : public testing::Test {
 protected:
  void SetUp() override {
    constexpr float kMotion = 0.25F;
    store_.apply(session_events(), kNow, kMotion);
  }
  [[nodiscard]] const StateStore& store() const { return store_; }

 private:
  StateStore store_;
};

TEST_F(ObserveTest, NowIsTheCurrentSceneWithItsOcrPending) {
  const json data = data_of(observe(args(), store(), kNow, kWall));
  EXPECT_EQ(data.at("scene"),
            (json{
                {"scene_id", 1},
                {"started", {{"t_ms", 4000}, {"wall", "2025-11-30T09:00:02.000Z"}}},
                {"stable", true},
                {"motion_level", 0.25},
                {"ocr_status", "pending"},
                {"ocr_age_ms", nullptr},
            }));
  EXPECT_EQ(data.at("text_blocks"), json::array());
  EXPECT_EQ(data.at("full_text"), "");
  EXPECT_EQ(data.at("change_regions"), json::array());
  EXPECT_EQ(data.at("consistency"), json::array());
}

TEST_F(ObserveTest, AnEarlierTimeShowsThatScenesBlocksInReadingOrder) {
  const json data = data_of(observe(args(proto::SessionMs{1000}), store(), kNow, kWall));
  EXPECT_EQ(data.at("scene").at("scene_id"), 0);
  EXPECT_EQ(data.at("scene").at("ocr_status"), "ready");
  EXPECT_EQ(data.at("scene").at("ocr_age_ms"), kNow - 300);
  EXPECT_EQ(texts(data), (std::vector<std::string>{"• 도착", "• 주행 중", "흐림"}));
  const json& first = data.at("text_blocks").at(0);
  EXPECT_EQ(first, (json{
                       {"block_id", "0:0"},
                       {"text", "• 도착"},
                       {"confidence", 0.9F},
                       {"bbox", {459, 186, 59, 24}},
                       {"line_index", 0},
                       {"role", "ui"},
                   }));
  EXPECT_EQ(data.at("text_blocks").at(2).at("block_id"), "0:3");
  EXPECT_EQ(data.at("full_text"), "• 도착 • 주행 중 흐림");
  ASSERT_EQ(data.at("consistency").size(), 1U);
  EXPECT_EQ(data.at("consistency").at(0).at("kind"), "exclusive_states");
}

TEST_F(ObserveTest, FlagsChooseSubtitlesConfidenceAndCount) {
  proto::ObserveArgs chosen = args(proto::SessionMs{1000});
  chosen.include_subtitles = true;
  chosen.min_confidence = 0.5;
  EXPECT_EQ(texts(data_of(observe(chosen, store(), kNow, kWall))),
            (std::vector<std::string>{"• 도착", "• 주행 중", "도착 화면이에요"}));
  chosen.max_blocks = 1;
  const json one = data_of(observe(chosen, store(), kNow, kWall));
  EXPECT_EQ(texts(one), (std::vector<std::string>{"• 도착"}));
  EXPECT_EQ(one.at("full_text"), "• 도착");
}

TEST_F(ObserveTest, AWallTimeIsSessionTimeAtTheSessionsSpeed) {
  const proto::TimeArg at = kWall.start + std::chrono::milliseconds{2500};  // media 5000 at 2x
  EXPECT_EQ(data_of(observe(args(at), store(), kNow, kWall)).at("scene").at("scene_id"), 1);
  const proto::TimeArg early = kWall.start + std::chrono::milliseconds{1000};  // media 2000
  EXPECT_EQ(data_of(observe(args(early), store(), kNow, kWall)).at("scene").at("scene_id"), 0);
}

TEST_F(ObserveTest, ALaterTimeIsRangeInFutureWithTheWallTimeToWait) {
  const proto::Reply reply = observe(args(proto::SessionMs{kNow + 1001}), store(), kNow, kWall);
  ASSERT_TRUE(std::holds_alternative<proto::Error>(reply));
  const auto& error = std::get<proto::Error>(reply);
  EXPECT_EQ(error.code, proto::ErrorCode::kRangeInFuture);
  EXPECT_EQ(error.details.at("retry_after_ms"), 501);  // 1001 media ms at speed 2, rounded up
}

TEST(ObserveRetentionTest, ATimeMemoryNoLongerKeepsIsRangeEvicted) {
  StateStore store(std::chrono::milliseconds{1000});
  store.apply(session_events(), kNow, 0);
  const proto::Reply reply = observe(args(proto::SessionMs{1000}), store, kNow, kWall);
  ASSERT_TRUE(std::holds_alternative<proto::Error>(reply));
  EXPECT_EQ(std::get<proto::Error>(reply).code, proto::ErrorCode::kRangeEvicted);
  const proto::Reply before_start = observe(args(proto::SessionMs{-1}), store, kNow, kWall);
  EXPECT_EQ(std::get<proto::Error>(before_start).code, proto::ErrorCode::kRangeEvicted);
}

// NOLINTEND(readability-magic-numbers)

}  // namespace
}  // namespace democue::daemon
