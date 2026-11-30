#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/session_clock.h"
#include "democue/sources.h"
#include "democue_test/temp_path.h"
#include "fake_clock.h"

namespace democue {
namespace {

namespace fs = std::filesystem;
using std::chrono::microseconds;
using std::chrono::milliseconds;

constexpr int kFrames = 6;
constexpr double kFps = 30;
constexpr int kWidth = 64;
constexpr int kHeight = 48;
constexpr int kGrayStep = 40;

// A short MJPEG clip, written with OpenCV's own encoder and removed afterwards.
class TempVideo {
 public:
  TempVideo() {
    path_ = test::unique_temp_path("video") += ".avi";
    cv::VideoWriter writer(path_.string(), cv::CAP_OPENCV_MJPEG,
                           cv::VideoWriter::fourcc('M', 'J', 'P', 'G'), kFps,
                           cv::Size(kWidth, kHeight));
    for (int i = 0; i < kFrames; ++i) {
      writer.write(cv::Mat(kHeight, kWidth, CV_8UC3, cv::Scalar::all(i * kGrayStep)));
    }
  }
  TempVideo(const TempVideo&) = delete;
  TempVideo& operator=(const TempVideo&) = delete;
  TempVideo(TempVideo&&) = delete;
  TempVideo& operator=(TempVideo&&) = delete;
  ~TempVideo() { fs::remove(path_); }

  [[nodiscard]] const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

struct Delivered {
  std::int64_t t_ms;
  cv::Size size;
};

std::vector<Delivered> play(const fs::path& file, std::optional<double> speed,
                            test::FakeClock& clock, PipelineMetrics& metrics) {
  FileVideoSource source(file, speed);
  FrameQueue queue(2, Backpressure::kBlock, source.frame_size());
  source.start(queue, clock, metrics);
  std::vector<Delivered> out;
  Frame frame;
  while (queue.pop(frame)) {
    out.push_back({.t_ms = frame.t_ms, .size = frame.bgr.size()});
  }
  return out;
}

TEST(FileVideoSourceTest, DeliversEveryFrameWithItsPresentationTime) {
  const TempVideo video;
  test::FakeClock clock;
  PipelineMetrics metrics;
  const std::vector<Delivered> frames = play(video.path(), 1.0, clock, metrics);
  std::vector<std::int64_t> times;
  for (const Delivered& f : frames) {
    times.push_back(f.t_ms);
    EXPECT_EQ(f.size, cv::Size(kWidth, kHeight));
  }
  EXPECT_EQ(times, (std::vector<std::int64_t>{0, 33, 67, 100, 133, 167}));
  EXPECT_EQ(metrics.frames_in.load(), static_cast<std::uint64_t>(kFrames));
  EXPECT_EQ(metrics.last_frame_ms.load(), 167);
}

TEST(FileVideoSourceTest, WaitsForEachFrameOnTheSessionClockAtRealSpeed) {
  const TempVideo video;
  test::FakeClock clock;
  PipelineMetrics metrics;
  play(video.path(), 1.0, clock, metrics);
  const std::vector<SessionTime> expected{
      microseconds(33'333),  microseconds(66'667),  microseconds(100'000),
      microseconds(133'333), microseconds(166'667),
  };
  EXPECT_EQ(clock.sleeps(), expected);
}

TEST(FileVideoSourceTest, SpeedScalesTheWaitButNotTheFrameTime) {
  const TempVideo video;
  test::FakeClock clock;
  PipelineMetrics metrics;
  const std::vector<Delivered> frames = play(video.path(), 2.0, clock, metrics);
  ASSERT_EQ(clock.sleeps().size(), static_cast<std::size_t>(kFrames - 1));
  EXPECT_EQ(clock.sleeps().back(), microseconds(83'333));
  EXPECT_EQ(frames.back().t_ms, 167);
}

TEST(FileVideoSourceTest, MaxSpeedNeverWaits) {
  const TempVideo video;
  test::FakeClock clock;
  PipelineMetrics metrics;
  const std::vector<Delivered> frames = play(video.path(), std::nullopt, clock, metrics);
  EXPECT_TRUE(clock.sleeps().empty());
  EXPECT_EQ(frames.size(), static_cast<std::size_t>(kFrames));
}

TEST(FileVideoSourceTest, LateFramesAreRecordedAndStillDelivered) {
  constexpr milliseconds kStartedLate{100};
  const TempVideo video;
  test::FakeClock clock;
  clock.advance(kStartedLate);
  PipelineMetrics metrics;
  const std::vector<Delivered> frames = play(video.path(), 1.0, clock, metrics);
  EXPECT_EQ(frames.size(), static_cast<std::size_t>(kFrames));
  const LatencyStats late = latency_stats(metrics.decode_late.counts(), LatencyCounts{});
  EXPECT_EQ(late.count, static_cast<std::uint64_t>(kFrames));
  EXPECT_EQ(late.max, 101);  // frame 0 is due at 0 ms and goes out at 100 ms
  EXPECT_EQ(metrics.frames_dropped_queue_full.load(), 0U);
}

TEST(FileVideoSourceTest, StopEndsPlaybackBeforeTheNextFrameAndClosesTheQueue) {
  const TempVideo video;
  test::GatedClock clock;
  PipelineMetrics metrics;
  std::vector<std::int64_t> times;
  {
    FileVideoSource source(video.path(), 1.0);
    FrameQueue queue(kFrames, Backpressure::kBlock, source.frame_size());
    source.start(queue, clock, metrics);
    clock.wait_until_asleep();  // frame 0 is out, frame 1 waits for its time
    source.stop();
    clock.open();
    Frame frame;
    while (queue.pop(frame)) {
      times.push_back(frame.t_ms);
    }
  }
  EXPECT_EQ(times, (std::vector<std::int64_t>{0, 33}));
}

TEST(FileVideoSourceTest, ThrowsForAMissingFile) {
  EXPECT_THROW(FileVideoSource("/nonexistent/democue.mp4", 1.0), std::runtime_error);
}

}  // namespace
}  // namespace democue
