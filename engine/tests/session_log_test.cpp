#include "democue/session_log.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <opencv2/core.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "democue/compare/report.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/ocr_worker.h"
#include "democue/speech.h"
#include "democue/vision.h"
#include "log_files.h"

namespace democue {
namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;

constexpr milliseconds kSecond{1000};

using test::parse;
using test::read_file;
using test::read_lines;
using test::TempDir;

void add_frames(PipelineMetrics& metrics, int n, milliseconds vision_time) {
  metrics.frames_in += static_cast<std::uint64_t>(n);
  metrics.frames_processed += static_cast<std::uint64_t>(n);
  for (int i = 0; i < n; ++i) {
    metrics.vision.record(vision_time);
  }
}

TEST(SessionLogTest, WritesSceneEventsInOrderAsJsonLines) {
  const SceneStable stable{.scene_id = 0, .t_ms = 330, .keyframe = {.t_ms = 99, .sharpness = 12.5}};
  const SceneStart gradual{
      .scene_id = 1,
      .t_ms = 6400,
      .transition = Transition::kGradual,
      .diff_ratio = 0.004,
      .window_diff_ratio = 0.031,
  };
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  log.record(SceneStart{.scene_id = 0, .t_ms = 0, .transition = Transition::kStart});
  log.record(stable);
  log.record(gradual);
  log.write_events();

  const auto lines = read_lines(dir.path() / "scenes.jsonl");
  ASSERT_EQ(lines.size(), 3U);
  const cv::FileStorage first = parse(lines.at(1));
  EXPECT_EQ(static_cast<std::string>(first["event"]), "scene_stable");
  EXPECT_EQ(static_cast<int>(first["t_ms"]), 330);
  EXPECT_EQ(static_cast<int>(first["keyframe"]["t_ms"]), 99);
  EXPECT_DOUBLE_EQ(static_cast<double>(first["keyframe"]["sharpness"]), 12.5);
  const cv::FileStorage second = parse(lines.at(2));
  EXPECT_EQ(static_cast<std::string>(second["event"]), "scene_start");
  EXPECT_EQ(static_cast<int>(second["scene_id"]), 1);
  EXPECT_EQ(static_cast<std::string>(second["transition"]), "gradual");
  EXPECT_NEAR(static_cast<double>(second["transition_score"]["window_diff_ratio"]), 0.031, 1e-4);
}

TEST(SessionLogTest, EachMetricsLineCoversTheTimeSinceThePreviousOne) {
  constexpr int kFirstFrames = 30;
  constexpr milliseconds kFirstTime{3};
  constexpr std::size_t kQueueDepth = 2;
  constexpr int kSecondFrames = 15;
  constexpr milliseconds kSecondTime{7};
  constexpr std::uint64_t kDropped = 4;
  constexpr milliseconds kSecondLine{1500};
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  add_frames(metrics, kFirstFrames, kFirstTime);
  log.write_metrics(kSecond, kQueueDepth, 1);
  add_frames(metrics, kSecondFrames, kSecondTime);
  metrics.frames_dropped_queue_full += kDropped;
  log.write_metrics(kSecondLine, 0, 0);

  const auto lines = read_lines(dir.path() / "metrics.jsonl");
  ASSERT_EQ(lines.size(), 2U);
  const cv::FileStorage first = parse(lines.at(0));
  EXPECT_EQ(static_cast<int>(first["t_ms"]), 1000);
  EXPECT_DOUBLE_EQ(static_cast<double>(first["fps"]["vision"]), 30);
  EXPECT_EQ(static_cast<int>(first["queue"]["frame"]), 2);
  EXPECT_EQ(static_cast<int>(first["queue"]["ocr"]), 1);
  EXPECT_EQ(static_cast<int>(first["latency"]["vision"]["count"]), 30);
  EXPECT_EQ(static_cast<int>(first["latency"]["vision"]["p95"]), 4);
  const cv::FileStorage second = parse(lines.at(1));
  EXPECT_DOUBLE_EQ(static_cast<double>(second["fps"]["in"]), 30);  // 15 frames in 0.5 s
  EXPECT_EQ(static_cast<int>(second["latency"]["vision"]["max"]), 8);
  EXPECT_EQ(static_cast<int>(second["dropped"]["frames_queue_full"]), 4);
}

TEST(SessionLogTest, WritesOcrResultsAndDropsAsSceneOcrLines) {
  const Quad box{
      cv::Point2f{10, 20},
      cv::Point2f{110, 20},
      cv::Point2f{110, 44},
      cv::Point2f{10, 44},
  };
  const OcrReady ready{
      .scene_id = 3,
      .keyframe_t_ms = 7233,
      .image = cv::Size(1280, 720),
      .t_ms = 7650,
      .latency_ms = 1150,
      .detect_ms = 90,
      .recognize_ms = 240,
      .blocks = {{.text = "도착 \"5분\" \\\t", .confidence = 0.9814F, .box = box}},
  };
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  log.record(ready);
  log.record(OcrDropped{.scene_id = 4, .reason = OcrDropReason::kSuperseded});
  log.write_events();

  const auto lines = read_lines(dir.path() / "scenes.jsonl");
  ASSERT_EQ(lines.size(), 2U);
  const cv::FileStorage result = parse(lines.at(0));
  EXPECT_EQ(static_cast<std::string>(result["event"]), "scene_ocr");
  EXPECT_EQ(static_cast<std::string>(result["ocr_status"]), "ready");
  EXPECT_EQ(static_cast<int>(result["scene_id"]), 3);
  EXPECT_EQ(static_cast<int>(result["ocr_latency_ms"]), 1150);
  EXPECT_EQ(static_cast<int>(result["keyframe_t_ms"]), 7233);
  EXPECT_EQ(static_cast<int>(result["image"][0]), 1280);
  EXPECT_EQ(static_cast<int>(result["image"][1]), 720);
  const cv::FileNode block = result["blocks"][0];
  EXPECT_EQ(static_cast<std::string>(block["text"]), "도착 \"5분\" \\\t");
  EXPECT_NEAR(static_cast<double>(block["confidence"]), 0.981, 1e-3);
  EXPECT_EQ(static_cast<int>(block["box"][2][0]), 110);
  EXPECT_EQ(static_cast<int>(block["box"][2][1]), 44);
  const cv::FileStorage dropped = parse(lines.at(1));
  EXPECT_EQ(static_cast<int>(dropped["scene_id"]), 4);
  EXPECT_EQ(static_cast<std::string>(dropped["ocr_status"]), "dropped");
  EXPECT_EQ(static_cast<std::string>(dropped["reason"]), "superseded");
}

TEST(SessionLogTest, LeavesOutTheLatencyWhenTheSceneStartIsUnknown) {
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  OcrReady ready;
  ready.latency_ms = std::nullopt;
  log.record(ready);
  log.write_events();
  const auto lines = read_lines(dir.path() / "scenes.jsonl");
  ASSERT_EQ(lines.size(), 1U);
  const cv::FileStorage result = parse(lines.at(0));
  EXPECT_EQ(static_cast<std::string>(result["ocr_status"]), "ready");
  EXPECT_TRUE(result["ocr_latency_ms"].empty());
}

TEST(SessionLogTest, SummaryCoversTheWholeSession) {
  constexpr int kFirstFrames = 30;
  constexpr milliseconds kFirstTime{3};
  constexpr int kLaterFrames = 10;
  constexpr milliseconds kLaterTime{9};
  constexpr milliseconds kEnd{1400};
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  add_frames(metrics, kFirstFrames, kFirstTime);
  log.write_metrics(kSecond, 0, 0);
  add_frames(metrics, kLaterFrames, kLaterTime);
  log.write_summary(log.summary(kEnd));

  const cv::FileStorage summary = parse(read_file(dir.path() / "summary.json"));
  EXPECT_EQ(static_cast<int>(summary["duration_ms"]), 1400);
  EXPECT_EQ(static_cast<int>(summary["counts"]["frames_processed"]), 40);
  EXPECT_EQ(static_cast<int>(summary["latency_ms"]["vision"]["count"]), 40);
  EXPECT_EQ(static_cast<int>(summary["latency_ms"]["vision"]["max"]), 10);
}

TEST(SessionLogTest, SummaryMediaEndIsTheLaterOfVideoAndAudio) {
  constexpr std::int64_t kEarly = 5000;
  constexpr std::int64_t kLate = 6200;
  for (const bool audio_longer : {true, false}) {
    const TempDir dir;
    PipelineMetrics metrics;
    const SessionLog log(dir.path(), metrics, Backpressure::kBlock);
    metrics.last_frame_ms = audio_longer ? kEarly : kLate;
    metrics.audio_end_ms = audio_longer ? kLate : kEarly;
    log.write_summary(log.summary(kSecond));
    const cv::FileStorage summary = parse(read_file(dir.path() / "summary.json"));
    EXPECT_EQ(static_cast<int>(summary["media_end_ms"]), kLate);
  }
}

TEST(SessionLogTest, AudioPlaybackLatenessAndDropsAreLogged) {
  constexpr std::uint64_t kDroppedSamples = 320;
  constexpr milliseconds kLate{5};
  constexpr milliseconds kEnd{1200};
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  metrics.audio_late.record(kLate);
  metrics.audio_dropped_samples += kDroppedSamples;
  log.write_metrics(kSecond, 0, 0);
  log.write_summary(log.summary(kEnd));

  const cv::FileStorage line = parse(read_lines(dir.path() / "metrics.jsonl").at(0));
  EXPECT_EQ(static_cast<int>(line["latency"]["audio_late"]["max"]), 6);
  EXPECT_EQ(static_cast<int>(line["dropped"]["audio_samples"]), 320);
  const cv::FileStorage summary = parse(read_file(dir.path() / "summary.json"));
  EXPECT_EQ(static_cast<int>(summary["counts"]["audio_dropped_samples"]), 320);
  EXPECT_EQ(static_cast<int>(summary["latency_ms"]["audio_late"]["count"]), 1);
}

TEST(SessionLogTest, FullEventQueueDropsAndCountsInsteadOfWaiting) {
  constexpr std::size_t kOverflow = 3;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  for (std::size_t i = 0; i < kSessionLogCapacity + kOverflow; ++i) {
    log.record(SceneStart{.scene_id = static_cast<std::int64_t>(i)});
  }
  EXPECT_EQ(metrics.log_dropped.load(), kOverflow);
  log.write_events();
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size(), kSessionLogCapacity);
}

// The writer takes the event lock once per write_events. Offline (kBlock), T2 waits for it
// instead of dropping, so a writer running flat out loses no scene event.
TEST(SessionLogTest, BlockingLogKeepsEverySceneEventWhileTheWriterRuns) {
  constexpr int kRounds = 20;
  constexpr std::size_t kBatch = kSessionLogCapacity - 1;  // the queue never fills
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kBlock);
  std::atomic<int> writes{0};
  std::atomic<bool> done{false};
  std::jthread writer([&] {
    while (!done.load()) {
      log.write_events();
      writes.fetch_add(1);
    }
  });
  for (int round = 0; round < kRounds; ++round) {
    for (std::size_t i = 0; i < kBatch; ++i) {
      log.record(SceneStart{.scene_id = static_cast<std::int64_t>(i)});
    }
    // Two more writes guarantee one whole swap after the batch, so the next batch starts empty.
    const int seen = writes.load();
    while (writes.load() < seen + 2) {
    }
  }
  done.store(true);
  writer.join();
  EXPECT_EQ(metrics.log_dropped.load(), 0U);
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size(), kRounds * kBatch);
}

// Real time (kDropOldest): T2 never waits for the writer's lock. A record that finds it held is
// dropped and counted, so every event is either written or counted. The rounds stay below the
// queue capacity, so every drop here is a lock T2 did not wait for.
TEST(SessionLogTest, RealTimeSceneEventsDropAndCountWhileTheWriterHoldsTheLock) {
  constexpr int kMaxRounds = 1000;
  constexpr std::size_t kBatch = kSessionLogCapacity / 2;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  std::atomic<int> writes{0};
  std::atomic<bool> done{false};
  std::jthread writer([&] {
    while (!done.load()) {
      log.write_events();
      writes.fetch_add(1);
    }
  });
  std::size_t recorded = 0;
  for (int round = 0; round < kMaxRounds && metrics.log_dropped.load() == 0; ++round) {
    for (std::size_t i = 0; i < kBatch; ++i) {
      log.record(SceneStart{.scene_id = static_cast<std::int64_t>(recorded++)});
    }
    const int seen = writes.load();
    while (writes.load() < seen + 2) {
    }
  }
  done.store(true);
  writer.join();
  EXPECT_GT(metrics.log_dropped.load(), 0U);
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size() + metrics.log_dropped.load(), recorded);
}

// The journal writer's loop (T7): every event queued before close is written, with no wake-up
// lost between a record on one thread and the wait on the other.
TEST(SessionLogTest, JournalWriterWritesEveryEventQueuedBeforeClose) {
  constexpr int kEvents = 2000;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kBlock);
  std::jthread journal([&] {
    for (bool open = true; open;) {
      open = log.wait_events();
      log.write_events();
    }
  });
  for (int i = 0; i < kEvents; ++i) {
    log.record(SceneStart{.scene_id = i});
    log.record(Utterance{});
  }
  log.close();
  journal.join();
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size(), static_cast<std::size_t>(kEvents));
  EXPECT_EQ(read_lines(dir.path() / "utterances.jsonl").size(), static_cast<std::size_t>(kEvents));
  EXPECT_EQ(metrics.log_dropped.load(), 0U);
}

TEST(SessionLogTest, BlockingLogStillDropsWhenTheQueueIsFull) {
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kBlock);
  for (std::size_t i = 0; i <= kSessionLogCapacity; ++i) {
    log.record(SceneStart{.scene_id = static_cast<std::int64_t>(i)});
  }
  EXPECT_EQ(metrics.log_dropped.load(), 1U);
}

constexpr std::int64_t kLatencyMs = 812;
constexpr std::int64_t kDecodeMs = 251;

Utterance final_utterance() {
  const Utterance u{
      .utterance_id = 3,
      .t_start_ms = 6340,
      .t_end_ms = 12900,
      .text = "출발 \"전에는\"",
      .words =
          {
              {.text = "출발", .t_start_ms = 6400, .t_end_ms = 6800, .prob = 0.5F},
              {.text = "\"전에는\"", .t_start_ms = 6900, .t_end_ms = 7500, .prob = 0.25F},
          },
      .avg_prob = 0.375F,
      .degraded = false,
      .final = FinalInfo{.asr_latency_ms = kLatencyMs, .decode_ms = kDecodeMs},
  };
  return u;
}

TEST(SessionLogTest, WritesUtterancesAsJsonLines) {
  const Utterance partial{
      .utterance_id = 3,
      .t_start_ms = 6340,
      .t_end_ms = 6840,
      .text = "출",
      .words = {},
      .avg_prob = 0,
      .degraded = false,
      .final = std::nullopt,
  };
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  log.record(partial);
  log.record(final_utterance());
  log.write_events();

  const auto lines = read_lines(dir.path() / "utterances.jsonl");
  ASSERT_EQ(lines.size(), 2U);
  const cv::FileStorage first = parse(lines.at(0));
  EXPECT_EQ(static_cast<std::string>(first["event"]), "utterance");
  EXPECT_EQ(static_cast<std::string>(first["status"]), "partial");
  EXPECT_TRUE(first["asr_latency_ms"].isNone());
  const cv::FileStorage second = parse(lines.at(1));
  EXPECT_EQ(static_cast<std::string>(second["status"]), "final");
  EXPECT_EQ(static_cast<int>(second["utterance_id"]), 3);
  EXPECT_EQ(static_cast<int>(second["t_end_ms"]), 12900);
  EXPECT_EQ(static_cast<std::string>(second["text"]), "출발 \"전에는\"");
  EXPECT_EQ(static_cast<std::string>(second["words"][1]["text"]), "\"전에는\"");
  EXPECT_EQ(static_cast<int>(second["words"][1]["t_start_ms"]), 6900);
  EXPECT_DOUBLE_EQ(static_cast<double>(second["words"][0]["prob"]), 0.5);
  EXPECT_EQ(static_cast<int>(second["degraded"]), 0);
  EXPECT_EQ(static_cast<int>(second["asr_latency_ms"]), 812);
  EXPECT_EQ(static_cast<int>(second["decode_ms"]), 251);
}

TEST(SessionLogTest, WritesAnIntentLinePerRecord) {
  const compare::TimedIntent open{
      .intent_id = 1,
      .text = "도착 \"후\"",
      .t_start_ms = 1000,
      .t_end_ms = std::nullopt,
      .hint = compare::Hint::kAuto,
  };
  const compare::TimedIntent ended{
      .intent_id = 1,
      .text = "도착 \"후\"",
      .t_start_ms = 1000,
      .t_end_ms = 4000,
      .hint = compare::Hint::kScreen,
  };
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  log.record(open);
  log.record(ended);
  log.write_events();

  EXPECT_EQ(read_lines(dir.path() / "intents.jsonl"),
            (std::vector<std::string>{
                R"({"event":"intent","intent_id":1,"text":"도착 \"후\"","t_start_ms":1000,)"
                R"("t_end_ms":null,"hint":"auto"})",
                R"({"event":"intent","intent_id":1,"text":"도착 \"후\"","t_start_ms":1000,)"
                R"("t_end_ms":4000,"hint":"screen"})",
            }));
  EXPECT_EQ(read_lines(dir.path() / "utterances.jsonl"), std::vector<std::string>{});
}

TEST(SessionLogTest, UnknownLatencyIsNull) {
  Utterance offline = final_utterance();
  offline.final = FinalInfo{.asr_latency_ms = std::nullopt, .decode_ms = kDecodeMs};
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  log.record(offline);
  log.write_events();
  const cv::FileStorage line = parse(read_lines(dir.path() / "utterances.jsonl").at(0));
  EXPECT_TRUE(line["asr_latency_ms"].isNone());
  EXPECT_EQ(static_cast<int>(line["decode_ms"]), 251);
}

TEST(SessionLogTest, ControlCharactersAndBackslashesAreEscaped) {
  Utterance odd = final_utterance();
  odd.text = "a\\b\nc\td";
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  log.record(odd);
  log.write_events();
  const auto lines = read_lines(dir.path() / "utterances.jsonl");
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(static_cast<std::string>(parse(lines.at(0))["text"]), "a\\b\nc\td");
}

TEST(SessionLogTest, SummaryCountsFinalAndPartialUtterances) {
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  log.record(Utterance{});
  log.record(final_utterance());
  log.record(final_utterance());
  log.write_events();
  log.write_summary(log.summary(kSecond));
  const cv::FileStorage summary = parse(read_file(dir.path() / "summary.json"));
  EXPECT_EQ(static_cast<int>(summary["counts"]["utterances_final"]), 2);
  EXPECT_EQ(static_cast<int>(summary["counts"]["utterances_partial"]), 1);
}

TEST(SessionLogTest, FullUtteranceQueueDropsAndCountsInsteadOfWaiting) {
  constexpr std::size_t kOverflow = 2;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  for (std::size_t i = 0; i < kSessionLogCapacity + kOverflow; ++i) {
    log.record(Utterance{});
  }
  EXPECT_EQ(metrics.log_dropped.load(), kOverflow);
}

TEST(SessionLogTest, AsrSkipsAreLogged) {
  constexpr std::uint64_t kPartials = 2;
  constexpr std::uint64_t kSkippedMs = 24500;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  metrics.asr_partial_skipped += kPartials;
  metrics.asr_audio_skipped_ms += kSkippedMs;
  log.write_metrics(kSecond, 0, 0);
  log.write_summary(log.summary(kSecond));
  const cv::FileStorage line = parse(read_lines(dir.path() / "metrics.jsonl").at(0));
  EXPECT_EQ(static_cast<int>(line["dropped"]["asr_partial_skipped"]), 2);
  EXPECT_EQ(static_cast<int>(line["dropped"]["asr_audio_skipped_ms"]), 24500);
  const cv::FileStorage summary = parse(read_file(dir.path() / "summary.json"));
  EXPECT_EQ(static_cast<int>(summary["counts"]["asr_partial_skipped"]), 2);
  EXPECT_EQ(static_cast<int>(summary["counts"]["asr_audio_skipped_ms"]), 24500);
}

TEST(SessionLogTest, WriteEventsReturnsTheBatchInQueueOrder) {
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  log.record(SceneStart{.scene_id = 0});
  log.record(final_utterance());
  log.record(OcrDropped{.scene_id = 0});
  ASSERT_TRUE(log.wait_events());
  const auto written = log.write_events();
  const std::vector<JournalEvent> batch(written.begin(), written.end());
  ASSERT_EQ(batch.size(), 3U);
  EXPECT_TRUE(std::holds_alternative<SceneStart>(batch.at(0)));
  EXPECT_TRUE(std::holds_alternative<OcrDropped>(batch.at(1)));  // the scene queue comes first
  EXPECT_TRUE(std::holds_alternative<Utterance>(batch.at(2)));
  log.close();
  EXPECT_FALSE(log.wait_events());
  EXPECT_TRUE(log.write_events().empty());
}

TEST(SessionLogTest, ThrowsWhenTheDirectoryCannotBeCreated) {
  const TempDir dir;
  fs::create_directories(dir.path());
  std::ofstream(dir.path() / "file") << "x";
  PipelineMetrics metrics;
  EXPECT_THROW(SessionLog(dir.path() / "file" / "logs", metrics, Backpressure::kDropOldest),
               std::runtime_error);
}

}  // namespace
}  // namespace democue
