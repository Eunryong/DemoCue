#include "democue/session_log.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <opencv2/core.hpp>
#include <stdexcept>
#include <string>
#include <vector>

#include "democue/metrics.h"
#include "democue/vision.h"

namespace democue {
namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;

constexpr milliseconds kSecond{1000};

class TempDir {
 public:
  TempDir() {
    const auto* info = testing::UnitTest::GetInstance()->current_test_info();
    path_ = fs::temp_directory_path() / (std::string("democue_log_") + info->name());
    fs::remove_all(path_);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;
  ~TempDir() { fs::remove_all(path_); }

  [[nodiscard]] const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

std::string read_file(const fs::path& file) {
  std::ifstream in(file);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<std::string> read_lines(const fs::path& file) {
  std::ifstream in(file);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) {
    lines.push_back(line);
  }
  return lines;
}

using Storage = cv::FileStorage;
// NOLINTNEXTLINE(bugprone-signed-bitwise): OpenCV declares these mode flags in a plain int enum.
constexpr int kReadJsonText = Storage::READ | Storage::MEMORY | Storage::FORMAT_JSON;

cv::FileStorage parse(const std::string& json) { return {json, kReadJsonText}; }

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
  SessionLog log(dir.path(), metrics);
  log.record(SceneStart{.scene_id = 0, .t_ms = 0, .transition = Transition::kStart});
  log.record(stable);
  log.record(gradual);
  log.write_metrics(kSecond, 0);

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
  SessionLog log(dir.path(), metrics);
  add_frames(metrics, kFirstFrames, kFirstTime);
  log.write_metrics(kSecond, kQueueDepth);
  add_frames(metrics, kSecondFrames, kSecondTime);
  metrics.frames_dropped_queue_full += kDropped;
  log.write_metrics(kSecondLine, 0);

  const auto lines = read_lines(dir.path() / "metrics.jsonl");
  ASSERT_EQ(lines.size(), 2U);
  const cv::FileStorage first = parse(lines.at(0));
  EXPECT_EQ(static_cast<int>(first["t_ms"]), 1000);
  EXPECT_DOUBLE_EQ(static_cast<double>(first["fps"]["vision"]), 30);
  EXPECT_EQ(static_cast<int>(first["queue"]["frame"]), 2);
  EXPECT_EQ(static_cast<int>(first["latency"]["vision"]["count"]), 30);
  EXPECT_EQ(static_cast<int>(first["latency"]["vision"]["p95"]), 4);
  const cv::FileStorage second = parse(lines.at(1));
  EXPECT_DOUBLE_EQ(static_cast<double>(second["fps"]["in"]), 30);  // 15 frames in 0.5 s
  EXPECT_EQ(static_cast<int>(second["latency"]["vision"]["max"]), 8);
  EXPECT_EQ(static_cast<int>(second["dropped"]["frames_queue_full"]), 4);
}

TEST(SessionLogTest, SummaryCoversTheWholeSession) {
  constexpr int kFirstFrames = 30;
  constexpr milliseconds kFirstTime{3};
  constexpr int kLaterFrames = 10;
  constexpr milliseconds kLaterTime{9};
  constexpr milliseconds kEnd{1400};
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics);
  add_frames(metrics, kFirstFrames, kFirstTime);
  log.write_metrics(kSecond, 0);
  add_frames(metrics, kLaterFrames, kLaterTime);
  log.write_summary(kEnd);

  const cv::FileStorage summary = parse(read_file(dir.path() / "summary.json"));
  EXPECT_EQ(static_cast<int>(summary["duration_ms"]), 1400);
  EXPECT_EQ(static_cast<int>(summary["counts"]["frames_processed"]), 40);
  EXPECT_EQ(static_cast<int>(summary["latency_ms"]["vision"]["count"]), 40);
  EXPECT_EQ(static_cast<int>(summary["latency_ms"]["vision"]["max"]), 10);
}

TEST(SessionLogTest, FullEventQueueDropsAndCountsInsteadOfWaiting) {
  constexpr std::size_t kOverflow = 3;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics);
  for (std::size_t i = 0; i < kSessionLogCapacity + kOverflow; ++i) {
    log.record(SceneStart{.scene_id = static_cast<std::int64_t>(i)});
  }
  EXPECT_EQ(metrics.log_dropped.load(), kOverflow);
  log.write_metrics(kSecond, 0);
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size(), kSessionLogCapacity);
}

TEST(SessionLogTest, ThrowsWhenTheDirectoryCannotBeCreated) {
  const TempDir dir;
  fs::create_directories(dir.path());
  std::ofstream(dir.path() / "file") << "x";
  PipelineMetrics metrics;
  EXPECT_THROW(SessionLog(dir.path() / "file" / "logs", metrics), std::runtime_error);
}

}  // namespace
}  // namespace democue
