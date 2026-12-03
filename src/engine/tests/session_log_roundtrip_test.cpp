#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <opencv2/core.hpp>
#include <optional>
#include <string>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/snapshot.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/ocr_worker.h"
#include "democue/session_log.h"
#include "democue/shared/log_names.h"
#include "democue/shared/report_names.h"
#include "democue/speech.h"
#include "democue/vision.h"
#include "log_files.h"

namespace democue {
namespace {

using std::chrono::milliseconds;

// What SessionLog writes, compare::read_session_dir reads back: the two sides of the session log
// format are tested together so they cannot drift.
TEST(SessionLogRoundTripTest, ReaderGetsBackWhatTheLogWrote) {
  const Quad quad{
      cv::Point2f{10, 20},
      cv::Point2f{110, 20},
      cv::Point2f{110, 44},
      cv::Point2f{10, 44},
  };
  const Utterance final_utterance{
      .utterance_id = 4,
      .t_start_ms = 6340,
      .t_end_ms = 12900,
      .text = "출발 \"전에는\"",
      .words =
          {
              {
                  .text = "출발\"매출추이를",
                  .t_start_ms = 6400,
                  .t_end_ms = 6800,
                  .prob = 0.5F,
                  .morphs =
                      {
                          {.form = "출발", .tag = "NNG", .begin = 0, .end = 2},
                          {.form = "\"", .tag = "SSO", .begin = 2, .end = 3},
                          {.form = "매출", .tag = "NNG", .begin = 3, .end = 5},
                      },
              },
          },
      .avg_prob = 0.375F,
      .degraded = true,
      .final = FinalInfo{.asr_latency_ms = std::nullopt, .decode_ms = 251},
  };
  const OcrReady ready{
      .scene_id = 0,
      .keyframe_t_ms = 99,
      .image = cv::Size(1280, 720),
      .t_ms = 4100,
      .latency_ms = std::nullopt,
      .detect_ms = 90,
      .recognize_ms = 240,
      .blocks = {{.text = "도착 \"5분\"", .confidence = 0.75F, .box = quad}},
  };
  const SceneStable stable{.scene_id = 0, .t_ms = 330, .keyframe = {.t_ms = 99}};
  const SceneStart cut{.scene_id = 1, .t_ms = 4000, .transition = Transition::kCut};
  const SceneStart gradual{.scene_id = 2, .t_ms = 5200, .transition = Transition::kGradual};
  const Utterance partial{.utterance_id = 4, .text = "출", .words = {}, .final = std::nullopt};
  constexpr milliseconds kEnd{4500};
  const test::TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kBlock);
  log.record(SceneStart{.scene_id = 0, .t_ms = 0, .transition = Transition::kStart});
  log.record(stable);
  log.record(cut);
  log.record(ready);
  log.record(OcrDropped{.scene_id = 1, .reason = OcrDropReason::kQueueFull});
  log.record(gradual);
  log.record(partial);
  log.record(final_utterance);
  metrics.frames_dropped_queue_full = 1;
  metrics.ocr_dropped_queue_full = 1;
  metrics.ocr_dropped_superseded = 2;
  metrics.audio_dropped_samples = 3;
  constexpr std::uint64_t kSkippedMs = 40;
  constexpr std::uint64_t kPartialsSkipped = 9;
  constexpr std::int64_t kLastFrameMs = 8900;
  constexpr std::int64_t kAudioEndMs = 9000;
  metrics.asr_audio_skipped_ms = kSkippedMs;
  metrics.asr_partial_skipped = kPartialsSkipped;
  metrics.last_frame_ms = kLastFrameMs;
  metrics.audio_end_ms = kAudioEndMs;
  log.write_events();
  log.write_summary(log.summary(kEnd));

  const compare::SessionDir read = compare::read_session_dir(dir.path());
  ASSERT_TRUE(read.summary.has_value());
  const compare::SessionSummary summary = read.summary.value_or(compare::SessionSummary{});
  EXPECT_EQ(summary.wall_time_ms, 4500);
  EXPECT_EQ(read.media_end_ms, 9000);
  EXPECT_EQ(summary.dropped_total, 1U + 1U + 2U + 3U + 40U);
  EXPECT_EQ(summary.asr_gap_ms, 40);
  EXPECT_FALSE(read.input.has_value());
  EXPECT_TRUE(read.script.empty());

  const auto& scenes = read.snapshot.scenes;
  ASSERT_EQ(scenes.size(), 3U);
  EXPECT_EQ(scenes.at(0).scene_id, 0);
  EXPECT_EQ(scenes.at(0).t_start_ms, 0);
  EXPECT_EQ(scenes.at(0).t_end_ms, 4000);
  const auto& ocr = std::get<compare::OcrResult>(scenes.at(0).ocr);
  EXPECT_EQ(ocr.image_w, 1280);
  EXPECT_EQ(ocr.image_h, 720);
  ASSERT_EQ(ocr.blocks.size(), 1U);
  EXPECT_EQ(ocr.blocks.at(0).text, "도착 \"5분\"");
  EXPECT_FLOAT_EQ(ocr.blocks.at(0).confidence, 0.75F);
  EXPECT_EQ(ocr.blocks.at(0).box.x, 10);
  EXPECT_EQ(ocr.blocks.at(0).box.y, 20);
  EXPECT_EQ(ocr.blocks.at(0).box.w, 100);
  EXPECT_EQ(ocr.blocks.at(0).box.h, 24);
  EXPECT_EQ(scenes.at(1).t_start_ms, 4000);
  EXPECT_EQ(scenes.at(1).t_end_ms, 5200);
  EXPECT_EQ(std::get<compare::NoOcr>(scenes.at(1).ocr), compare::NoOcr::kDropped);
  EXPECT_EQ(scenes.at(2).t_end_ms, 9000);
  EXPECT_EQ(std::get<compare::NoOcr>(scenes.at(2).ocr), compare::NoOcr::kUnstable);

  ASSERT_EQ(read.snapshot.finals.size(), 1U);
  const Utterance& u = read.snapshot.finals.at(0);
  EXPECT_EQ(u.utterance_id, 4);
  EXPECT_EQ(u.t_start_ms, final_utterance.t_start_ms);
  EXPECT_EQ(u.t_end_ms, final_utterance.t_end_ms);
  EXPECT_EQ(u.text, final_utterance.text);
  EXPECT_FLOAT_EQ(u.avg_prob, final_utterance.avg_prob);
  EXPECT_TRUE(u.degraded);
  EXPECT_TRUE(u.final.has_value());
  ASSERT_EQ(u.words.size(), 1U);
  EXPECT_EQ(u.words.at(0).text, "출발\"매출추이를");
  EXPECT_EQ(u.words.at(0).morphs, final_utterance.words.at(0).morphs);
  EXPECT_EQ(u.words.at(0).t_start_ms, 6400);
  EXPECT_EQ(u.words.at(0).t_end_ms, 6800);
  EXPECT_FLOAT_EQ(u.words.at(0).prob, 0.5F);
}

TEST(SessionLogRoundTripTest, WritesAnIntentLinePerRecord) {
  const compare::TimedIntent open{
      .intent_id = 1,
      .text = "도착 \"후\"",
      .t_start_ms = 1000,
      .t_end_ms = std::nullopt,
      .hint = Hint::kAuto,
  };
  const compare::TimedIntent ended{
      .intent_id = 1,
      .text = "도착 \"후\"",
      .t_start_ms = 1000,
      .t_end_ms = 4000,
      .hint = Hint::kScreen,
  };
  const test::TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  ASSERT_TRUE(log.record(open));
  ASSERT_TRUE(log.record(ended));
  log.write_events();

  EXPECT_EQ(test::read_lines(dir.path() / "intents.jsonl"),
            (std::vector<std::string>{
                R"({"event":"intent","intent_id":1,"text":"도착 \"후\"","t_start_ms":1000,)"
                R"("t_end_ms":null,"hint":"auto"})",
                R"({"event":"intent","intent_id":1,"text":"도착 \"후\"","t_start_ms":1000,)"
                R"("t_end_ms":4000,"hint":"screen"})",
            }));
  EXPECT_EQ(test::read_lines(dir.path() / "utterances.jsonl"), std::vector<std::string>{});
}

TEST(SessionLogRoundTripTest, TheReportReadsTheLastLineOfEachIntent) {
  const test::TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  const compare::TimedIntent first{
      .intent_id = 1,
      .text = "도착 후에는",
      .t_start_ms = 1000,
      .t_end_ms = std::nullopt,
      .hint = Hint::kAuto,
  };
  const compare::TimedIntent ended{
      .intent_id = 1,
      .text = "도착 후에는",
      .t_start_ms = 1000,
      .t_end_ms = 4000,
      .hint = Hint::kNone,
  };
  const compare::TimedIntent second{
      .intent_id = 2,
      .text = "출발",
      .t_start_ms = 5000,
      .t_end_ms = 6000,
      .hint = Hint::kScreen,
  };
  ASSERT_TRUE(log.record(first));
  ASSERT_TRUE(log.record(second));
  ASSERT_TRUE(log.record(ended));
  log.write_events();

  const compare::SessionDir read = compare::read_session_dir(dir.path());
  ASSERT_EQ(read.intents.size(), 2U);
  EXPECT_EQ(read.intents.at(0).intent_id, 1);
  EXPECT_EQ(read.intents.at(0).text, "도착 후에는");
  EXPECT_EQ(read.intents.at(0).t_start_ms, 1000);
  EXPECT_EQ(read.intents.at(0).t_end_ms, 4000);
  EXPECT_EQ(read.intents.at(0).hint, Hint::kNone);
  EXPECT_EQ(read.intents.at(1).intent_id, 2);
  EXPECT_EQ(read.intents.at(1).hint, Hint::kScreen);
}

}  // namespace
}  // namespace democue
