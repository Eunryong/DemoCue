#include <gtest/gtest.h>

#include <cstdint>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <optional>
#include <variant>
#include <vector>

#include "democue/frame_queue.h"
#include "democue/shared/log_names.h"
#include "democue/vision.h"

namespace democue {
namespace {

constexpr std::int64_t kFrameMs = 33;
constexpr int kWidth = 640;
constexpr int kHeight = 360;
constexpr int kStill = 30;  // 1 s, well past stable_ms
constexpr double kWhite = 255;

// Black and white 8 px blocks: high contrast like UI text and edges, so screens differ strongly.
cv::Mat texture(unsigned seed) {
  constexpr int kBlock = 8;
  cv::Mat blocks(kHeight / kBlock, kWidth / kBlock, CV_8UC1);
  cv::RNG rng(seed);
  rng.fill(blocks, cv::RNG::UNIFORM, 0, 2);
  blocks *= kWhite;
  cv::Mat gray;
  cv::resize(blocks, gray, cv::Size(kWidth, kHeight), 0, 0, cv::INTER_NEAREST);
  cv::Mat bgr;
  cv::cvtColor(gray, bgr, cv::COLOR_GRAY2BGR);
  return bgr;
}

// Feeds frames at 30 fps and keeps every event. Like T1, it writes each image into one reused
// Frame, so a keyframe that shared a buffer with the frame would be overwritten.
class Player {
 public:
  explicit Player(const SceneThresholds& thresholds = kSceneThresholds) : worker_(thresholds) {}

  void play(const cv::Mat& bgr, int frames = 1) {
    for (int i = 0; i < frames; ++i) {
      frame_.t_ms = next_ * kFrameMs;
      bgr.copyTo(frame_.bgr);
      if (const std::optional<SceneEvent> e = worker_.process(frame_)) {
        events_.push_back(*e);
      }
      ++next_;
    }
  }

  // Crossfade from `a` to `b` over `frames` frames, both ends excluded.
  void fade(const cv::Mat& a, const cv::Mat& b, int frames) {
    cv::Mat mix;
    for (int i = 1; i <= frames; ++i) {
      const double w = static_cast<double>(i) / (frames + 1);
      cv::addWeighted(a, 1 - w, b, w, 0, mix);
      play(mix);
    }
  }

  // The input ends after the frames played so far.
  void finish() {
    if (const std::optional<SceneStable> e = worker_.finish(frame_)) {
      events_.emplace_back(*e);
    }
  }

  cv::Mat take_keyframe() {
    cv::Mat image;
    worker_.take_keyframe(image);
    return image;
  }

  [[nodiscard]] double motion() const { return worker_.motion(); }
  [[nodiscard]] std::vector<SceneStart> starts() const { return only<SceneStart>(); }
  [[nodiscard]] std::vector<SceneStable> stables() const { return only<SceneStable>(); }

 private:
  template <class T>
  [[nodiscard]] std::vector<T> only() const {
    std::vector<T> out;
    for (const SceneEvent& e : events_) {
      if (const auto* x = std::get_if<T>(&e)) {
        out.push_back(*x);
      }
    }
    return out;
  }

  VisionWorker worker_;
  Frame frame_;
  std::int64_t next_ = 0;
  std::vector<SceneEvent> events_;
};

TEST(VisionWorkerTest, FirstFrameStartsSceneZero) {
  Player p;
  p.play(texture(1));
  ASSERT_EQ(p.starts().size(), 1U);
  EXPECT_EQ(p.starts().at(0).scene_id, 0);
  EXPECT_EQ(p.starts().at(0).t_ms, 0);
  EXPECT_EQ(p.starts().at(0).transition, Transition::kStart);
}

TEST(VisionWorkerTest, MotionRisesWithAChangeAndFallsBackOnceTheScreenIsStill) {
  constexpr int kAverageFrames = 5;
  Player p;
  p.play(texture(1), kStill);
  EXPECT_DOUBLE_EQ(p.motion(), 0);
  p.play(texture(2));
  EXPECT_GT(p.motion(), kSceneThresholds.motion_ratio);
  p.play(texture(2), kAverageFrames);
  EXPECT_DOUBLE_EQ(p.motion(), 0);
}

TEST(VisionWorkerTest, StillSceneBecomesStableAfterStableMs) {
  Player p;
  p.play(texture(1), kStill);
  ASSERT_EQ(p.stables().size(), 1U);
  const SceneStable s = p.stables().at(0);
  EXPECT_EQ(s.scene_id, 0);
  // Quiet from frame 1 (33 ms); the first frame at least 300 ms later is frame 11.
  EXPECT_EQ(s.t_ms, 11 * kFrameMs);
}

TEST(VisionWorkerTest, KeyframeIsTheSharpestFrameOfTheQuietSpan) {
  constexpr int kBefore = 4;
  const cv::Mat sharp = texture(1);
  cv::Mat soft;
  const cv::Size blur{5, 5};
  cv::GaussianBlur(sharp, soft, blur, 0);
  // Only a small patch differs, so the switch stays below the motion threshold.
  const cv::Rect patch{0, 0, 40, 20};
  const cv::Mat sharper = soft.clone();
  sharp(patch).copyTo(sharper(patch));
  Player p;
  p.play(soft, kBefore);
  p.play(sharper);
  p.play(soft, kStill);
  ASSERT_EQ(p.stables().size(), 1U);
  EXPECT_EQ(p.stables().at(0).keyframe.t_ms, kBefore * kFrameMs);
  // OCR gets that frame itself, at the size it arrived.
  const cv::Mat keyframe = p.take_keyframe();
  ASSERT_EQ(keyframe.size(), sharper.size());
  EXPECT_EQ(cv::norm(keyframe, sharper, cv::NORM_INF), 0);
}

TEST(VisionWorkerTest, HardCutStartsACutScene) {
  Player p;
  p.play(texture(1), kStill);
  p.play(texture(2), kStill);
  const std::vector<SceneStart> starts = p.starts();
  ASSERT_EQ(starts.size(), 2U);
  EXPECT_EQ(starts.at(1).scene_id, 1);
  EXPECT_EQ(starts.at(1).t_ms, kStill * kFrameMs);
  EXPECT_EQ(starts.at(1).transition, Transition::kCut);
  EXPECT_GT(starts.at(1).diff_ratio, kSceneThresholds.cut_ratio);
  ASSERT_EQ(p.stables().size(), 2U);
  EXPECT_EQ(p.stables().at(1).scene_id, 1);
}

TEST(VisionWorkerTest, CrossfadeStartsExactlyOneGradualSceneInsideTheFade) {
  constexpr int kHold = 40;
  constexpr int kFade = 15;  // 0.5 s, like the synthetic demos
  const cv::Mat a = texture(1);
  const cv::Mat b = texture(2);
  Player p;
  p.play(a, kHold);
  p.fade(a, b, kFade);
  p.play(b, kHold);
  const std::vector<SceneStart> starts = p.starts();
  ASSERT_EQ(starts.size(), 2U);
  EXPECT_EQ(starts.at(1).transition, Transition::kGradual);
  EXPECT_GE(starts.at(1).t_ms, kHold * kFrameMs);
  EXPECT_LE(starts.at(1).t_ms, (kHold + kFade) * kFrameMs);
  ASSERT_EQ(p.stables().size(), 2U);
  EXPECT_GT(p.stables().at(1).t_ms, (kHold + kFade) * kFrameMs);
}

TEST(VisionWorkerTest, SmallMovingPatchKeepsTheScene) {
  constexpr int kFrames = 60;
  const cv::Mat base = texture(1);
  const cv::Mat other = texture(3);
  const cv::Rect patch{100, 100, 48, 36};  // under 1% of the frame, like a blinking cursor or clock
  const cv::Mat moved = base.clone();
  other(patch).copyTo(moved(patch));
  Player p;
  for (int i = 0; i < kFrames; ++i) {
    p.play(i % 2 == 0 ? base : moved);
  }
  EXPECT_EQ(p.starts().size(), 1U);
  EXPECT_EQ(p.stables().size(), 1U);
}

TEST(VisionWorkerTest, SceneThatChangesBeforeSettlingIsNeverStable) {
  constexpr int kShort = 10;  // 330 ms, shorter than stable_ms below
  constexpr int kLong = 40;   // 1.3 s
  SceneThresholds thresholds = kSceneThresholds;
  constexpr std::int64_t kSlowSettle = 1000;
  thresholds.stable_ms = kSlowSettle;
  Player p(thresholds);
  p.play(texture(1), kShort);
  p.play(texture(2), kShort);
  p.play(texture(3), kLong);
  ASSERT_EQ(p.starts().size(), 3U);
  ASSERT_EQ(p.stables().size(), 1U);
  EXPECT_EQ(p.stables().at(0).scene_id, 2);
}

// A file that ends 200 ms into a still screen (stable_ms is 300) still gets that screen OCR'd,
// with the sharpest quiet frame as before.
TEST(VisionWorkerTest, InputEndingWhileSettlingMakesTheSceneStable) {
  constexpr int kShortStill = 7;
  Player p;
  p.play(texture(1), kStill);
  p.play(texture(2), kShortStill);
  ASSERT_EQ(p.stables().size(), 1U);
  p.finish();
  ASSERT_EQ(p.stables().size(), 2U);
  EXPECT_EQ(p.stables().at(1).scene_id, 1);
  EXPECT_EQ(p.stables().at(1).t_ms, (kStill + kShortStill - 1) * kFrameMs);
  const cv::Mat keyframe = p.take_keyframe();
  EXPECT_EQ(cv::norm(keyframe, texture(2), cv::NORM_INF), 0);
}

// Ending on the cut frame itself: the scene never went quiet, so the last frame is the keyframe.
TEST(VisionWorkerTest, InputEndingOnTheCutFrameOcrsThatFrame) {
  Player p;
  p.play(texture(1), kStill);
  p.play(texture(2));
  ASSERT_EQ(p.starts().size(), 2U);
  p.finish();
  ASSERT_EQ(p.stables().size(), 2U);
  EXPECT_EQ(p.stables().at(1).scene_id, 1);
  EXPECT_EQ(p.stables().at(1).keyframe.t_ms, kStill * kFrameMs);
  const cv::Mat keyframe = p.take_keyframe();
  EXPECT_EQ(cv::norm(keyframe, texture(2), cv::NORM_INF), 0);
}

TEST(VisionWorkerTest, InputEndingOnAStableSceneAddsNothing) {
  Player p;
  p.play(texture(1), kStill);
  p.finish();
  EXPECT_EQ(p.stables().size(), 1U);
  Player empty;
  empty.finish();
  EXPECT_TRUE(empty.stables().empty());
}

}  // namespace
}  // namespace democue
