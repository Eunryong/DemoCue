#include "democue/ocr_worker.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <opencv2/core.hpp>
#include <optional>
#include <semaphore>
#include <string>
#include <thread>
#include <vector>

#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/picture.h"
#include "democue/session_log.h"
#include "democue/vision.h"
#include "democue_test/fake_picture.h"
#include "fake_clock.h"
#include "log_files.h"

namespace democue {
namespace {

using std::chrono::milliseconds;
using test::parse;
using test::read_lines;

constexpr milliseconds kDetect{400};
constexpr milliseconds kRecognize{100};

// Fake model inference: each OCR stays busy until the test finishes it, then takes kDetect plus
// kRecognize of session time. The semaphores order the two threads, so no test sleeps.
// Counting semaphores, so release_all can unblock a worker that a failing test left waiting.
class GatedOcr final : public OcrEngine {
 public:
  explicit GatedOcr(test::FakeClock& clock) : clock_(clock) {}

  std::vector<Quad> detect(const cv::Mat& /*bgr*/) override {
    started_.release();
    finish_.acquire();
    clock_.advance(kDetect);
    return {Quad{}};
  }

  std::vector<OcrBlock> recognize(const cv::Mat& /*bgr*/, const std::vector<Quad>& boxes) override {
    clock_.advance(kRecognize);
    return {OcrBlock{.text = "도착", .confidence = 1.0F, .box = boxes.at(0)}};
  }

  // Waits until the worker is inside an OCR, then lets that OCR finish.
  void finish_next() {
    started_.acquire();
    finish_.release();
  }

  void wait_until_busy() { started_.acquire(); }
  void finish() { finish_.release(); }
  void release_all() { finish_.release(kOcrRequestQueueCapacity + 1); }

 private:
  test::FakeClock& clock_;
  std::counting_semaphore<> started_{0};
  std::counting_semaphore<> finish_{0};
};

// The T2 to T3 hand-off with a gated fake engine. T2's side runs on the test thread.
class Rig {
 public:
  explicit Rig(Backpressure policy = Backpressure::kDropOldest, PictureScores pictures = {})
      : queue_(log_, metrics_, policy), pictures_(pictures) {}
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;
  Rig(Rig&&) = delete;
  Rig& operator=(Rig&&) = delete;
  // A failed assertion can leave the worker inside an OCR or waiting for requests.
  ~Rig() {
    queue_.close();
    ocr_.release_all();
  }

  void push(std::int64_t scene_id, std::int64_t scene_start_ms, cv::Size keyframe = {}) {
    OcrRequest r;
    r.scene_id = scene_id;
    r.scene_start_ms = scene_start_ms;
    r.bgr.create(keyframe, CV_8UC3);
    queue_.push(r);
  }
  void cancel_before(std::int64_t scene_id) { queue_.cancel_before(scene_id); }
  void start_worker() {
    worker_ = std::jthread([this] { run_ocr_worker(queue_, ocr_, pictures_, clock_, log_); });
  }

  // Ends the stream, waits for the worker and returns the scenes.jsonl lines.
  std::vector<cv::FileStorage> finish_and_read() {
    queue_.close();
    worker_.join();
    log_.write_events();
    std::vector<cv::FileStorage> lines;
    for (const std::string& line : read_lines(dir_.path() / "scenes.jsonl")) {
      lines.push_back(parse(line));
    }
    return lines;
  }

  void close() { queue_.close(); }
  [[nodiscard]] std::size_t pending() const { return queue_.size(); }
  [[nodiscard]] const PipelineMetrics& metrics() const { return metrics_; }
  test::FakeClock& clock() { return clock_; }
  GatedOcr& ocr() { return ocr_; }

 private:
  test::TempDir dir_;
  test::FakeClock clock_;
  PipelineMetrics metrics_;
  SessionLog log_{dir_.path(), metrics_, Backpressure::kDropOldest};
  OcrRequestQueue queue_;
  GatedOcr ocr_{clock_};
  test::FakePictureEncoder pictures_;
  std::jthread worker_;  // last, so it is joined first
};

TEST(OcrWorkerTest, NewSceneCancelsTheRequestWaitingBehindASlowOcr) {
  constexpr milliseconds kSceneZeroStable{900};
  constexpr std::int64_t kSceneOneStartMs = 1000;
  constexpr std::int64_t kSceneTwoStartMs = 1200;
  Rig rig;
  rig.clock().advance(kSceneZeroStable);
  rig.push(0, 0);
  rig.start_worker();
  rig.ocr().wait_until_busy();
  // While scene 0 is being read, scene 1 starts and settles, then scene 2 starts and settles.
  rig.cancel_before(1);
  rig.push(1, kSceneOneStartMs);
  rig.cancel_before(2);
  rig.push(2, kSceneTwoStartMs);
  EXPECT_EQ(rig.metrics().ocr_dropped_superseded.load(), 1U);
  EXPECT_EQ(rig.metrics().ocr_dropped_queue_full.load(), 0U);
  ASSERT_EQ(rig.pending(), 1U);
  rig.ocr().finish();
  rig.ocr().finish_next();

  const std::vector<cv::FileStorage> lines = rig.finish_and_read();
  ASSERT_EQ(lines.size(), 3U);
  EXPECT_EQ(static_cast<int>(lines.at(0)["scene_id"]), 1);
  EXPECT_EQ(static_cast<std::string>(lines.at(0)["ocr_status"]), "dropped");
  EXPECT_EQ(static_cast<std::string>(lines.at(0)["reason"]), "superseded");
  // Scene 0: OCR starts at 900 ms and takes 500 ms.
  EXPECT_EQ(static_cast<int>(lines.at(1)["scene_id"]), 0);
  EXPECT_EQ(static_cast<std::string>(lines.at(1)["ocr_status"]), "ready");
  EXPECT_EQ(static_cast<int>(lines.at(1)["ocr_latency_ms"]), 1400);
  EXPECT_EQ(static_cast<int>(lines.at(1)["detect_ms"]), 400);
  EXPECT_EQ(static_cast<int>(lines.at(1)["recognize_ms"]), 100);
  EXPECT_EQ(static_cast<std::string>(lines.at(1)["blocks"][0]["text"]), "도착");
  // Scene 2 started at 1200 ms, waited for scene 0 until 1400 ms and was ready at 1900 ms.
  EXPECT_EQ(static_cast<int>(lines.at(2)["scene_id"]), 2);
  EXPECT_EQ(static_cast<int>(lines.at(2)["ocr_latency_ms"]), 700);
  EXPECT_EQ(static_cast<int>(lines.at(2)["t_ms"]), 1900);
}

TEST(OcrWorkerTest, ResultCarriesTheKeyframeSizeItsBoxesReferTo) {
  constexpr int kWidth = 64;
  constexpr int kHeight = 48;
  Rig rig;
  rig.push(0, 0, cv::Size(kWidth, kHeight));
  rig.start_worker();
  rig.ocr().finish_next();
  const std::vector<cv::FileStorage> lines = rig.finish_and_read();
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(static_cast<int>(lines.at(0)["image"][0]), kWidth);
  EXPECT_EQ(static_cast<int>(lines.at(0)["image"][1]), kHeight);
}

TEST(OcrWorkerTest, ResultCarriesThePictureScoresOfTheSameKeyframe) {
  constexpr float kScore = 0.21F;
  PictureScores scores;
  scores.at(0) = {.score = kScore, .box = cv::Rect(1, 2, 3, 4)};
  Rig rig(Backpressure::kDropOldest, scores);
  rig.push(0, 0, cv::Size(1, 1));
  rig.start_worker();
  rig.ocr().finish_next();
  const std::vector<cv::FileStorage> lines = rig.finish_and_read();
  ASSERT_EQ(lines.size(), 1U);
  const cv::FileNode character = lines.at(0)["pictures"][0];
  EXPECT_EQ(static_cast<std::string>(character["class"]), "character");
  EXPECT_NEAR(static_cast<double>(character["score"]), kScore, 1e-4);
  EXPECT_EQ(static_cast<int>(character["box"][2]), 3);
}

TEST(OcrWorkerTest, FullQueueDropsItsOldestRequestWithoutWaiting) {
  Rig rig;
  rig.push(0, 0);
  rig.start_worker();
  rig.ocr().wait_until_busy();
  rig.push(1, 0);
  rig.push(2, 0);
  rig.push(3, 0);  // returns at once although the worker is still busy
  EXPECT_EQ(rig.metrics().ocr_dropped_superseded.load(), 0U);
  ASSERT_EQ(rig.metrics().ocr_dropped_queue_full.load(), 1U);
  rig.ocr().finish();
  rig.ocr().finish_next();
  rig.ocr().finish_next();

  const std::vector<cv::FileStorage> lines = rig.finish_and_read();
  ASSERT_EQ(lines.size(), 4U);
  EXPECT_EQ(static_cast<int>(lines.at(0)["scene_id"]), 1);
  EXPECT_EQ(static_cast<std::string>(lines.at(0)["reason"]), "queue_full");
  const std::vector<int> ready{
      static_cast<int>(lines.at(1)["scene_id"]),
      static_cast<int>(lines.at(2)["scene_id"]),
      static_cast<int>(lines.at(3)["scene_id"]),
  };
  EXPECT_EQ(ready, (std::vector<int>{0, 2, 3}));
}

TEST(OcrWorkerTest, OfflineQueueWaitsForRoomAndKeepsEveryScene) {
  Rig rig(Backpressure::kBlock);
  rig.push(0, 0);
  rig.start_worker();
  rig.ocr().wait_until_busy();
  rig.cancel_before(1);
  rig.push(1, 0);
  rig.cancel_before(2);
  rig.push(2, 0);
  // The queue is full, so this push returns only once the worker takes scene 1.
  std::jthread producer([&rig] {
    rig.cancel_before(3);
    rig.push(3, 0);
  });
  rig.ocr().finish();
  producer.join();
  rig.ocr().release_all();  // scenes 1 to 3; a queue that dropped any leaves permits unused

  const std::vector<cv::FileStorage> lines = rig.finish_and_read();
  EXPECT_EQ(rig.metrics().ocr_dropped_superseded.load(), 0U);
  EXPECT_EQ(rig.metrics().ocr_dropped_queue_full.load(), 0U);
  std::vector<int> ready;
  for (const cv::FileStorage& line : lines) {
    EXPECT_EQ(static_cast<std::string>(line["ocr_status"]), "ready");
    ready.push_back(static_cast<int>(line["scene_id"]));
  }
  EXPECT_EQ(ready, (std::vector<int>{0, 1, 2, 3}));
}

// When the OCR worker stops on an error the queue is closed; a T2 push waiting for room at
// speed=max must return instead of blocking the pipeline.
TEST(OcrWorkerTest, ClosingTheOfflineQueueReleasesAWaitingPush) {
  Rig rig(Backpressure::kBlock);
  rig.push(0, 0);
  rig.push(1, 0);
  std::jthread producer([&rig] { rig.push(2, 0); });  // waits: the queue is full, no worker
  rig.close();
  producer.join();
  EXPECT_EQ(rig.pending(), 2U);
}

TEST(OcrRequesterTest, NewSceneCancelsAndStableSceneQueuesItsSessionStartTime) {
  constexpr double kDoubleSpeed = 2.0;
  constexpr SceneStart kFirst{.scene_id = 1, .t_ms = 2000};
  constexpr SceneStable kFirstStable{.scene_id = 1, .t_ms = 2400, .keyframe = {.t_ms = 2300}};
  constexpr SceneStart kSecond{.scene_id = 2, .t_ms = 3000};
  constexpr SceneStable kSecondStable{.scene_id = 2, .t_ms = 3400, .keyframe = {.t_ms = 3300}};
  const test::TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  OcrRequestQueue queue(log, metrics, Backpressure::kDropOldest);
  OcrRequester requester(queue, kDoubleSpeed);
  VisionWorker worker;
  const std::vector<SceneEvent> events{kFirst, kFirstStable, kSecond, kSecondStable};
  for (const SceneEvent& event : events) {
    requester.on_scene_event(event, worker);
  }
  EXPECT_EQ(metrics.ocr_dropped_superseded.load(), 1U);
  ASSERT_EQ(queue.size(), 1U);
  OcrRequest request;
  ASSERT_TRUE(queue.pop(request));
  EXPECT_EQ(request.scene_id, 2);
  // At double speed the frame at 3000 ms arrives 1500 ms into the session.
  EXPECT_EQ(request.scene_start_ms, 1500);
  EXPECT_EQ(request.keyframe_t_ms, kSecondStable.keyframe.t_ms);
}

TEST(OcrRequesterTest, SpeedMaxLeavesTheSceneStartUnknown) {
  const test::TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  OcrRequestQueue queue(log, metrics, Backpressure::kDropOldest);
  OcrRequester requester(queue, std::nullopt);
  VisionWorker worker;
  requester.on_scene_event(SceneStart{.scene_id = 0, .t_ms = 0}, worker);
  constexpr SceneStable kStable{.scene_id = 0, .t_ms = 400, .keyframe = {}};
  requester.on_scene_event(kStable, worker);
  OcrRequest request;
  ASSERT_TRUE(queue.pop(request));
  EXPECT_EQ(request.scene_start_ms, std::nullopt);
}

}  // namespace
}  // namespace democue
