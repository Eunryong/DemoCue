#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <optional>
#include <utility>
#include <variant>

#include "democue/frame_queue.h"
#include "democue/shared/log_names.h"
#include "democue/vision.h"

namespace democue {

namespace {

constexpr int kLongSide = 640;             // design.md 5.3 (draft)
constexpr std::size_t kMotionFrames = 5;   // motion average over about 170 ms at 30 fps
constexpr std::size_t kWindowFrames = 21;  // 0.7 s at 30 fps: a 0.5 s crossfade plus margin
constexpr double kMaxPixel = 255;

}  // namespace

VisionWorker::VisionWorker(const SceneThresholds& thresholds)
    : thresholds_(thresholds), motion_(kMotionFrames, 0.0), past_(kWindowFrames) {}

void VisionWorker::downscale(const cv::Mat& bgr) {
  const double scale = static_cast<double>(kLongSide) / std::max(bgr.cols, bgr.rows);
  const cv::Size size(static_cast<int>(std::lround(bgr.cols * scale)),
                      static_cast<int>(std::lround(bgr.rows * scale)));
  cv::resize(bgr, small_, size, 0, 0, cv::INTER_AREA);
  cv::cvtColor(small_, gray_, cv::COLOR_BGR2GRAY);
}

double VisionWorker::changed_share(const cv::Mat& reference, int pixel_delta) {
  cv::absdiff(gray_, reference, diff_);
  cv::threshold(diff_, mask_, pixel_delta, kMaxPixel, cv::THRESH_BINARY);
  return static_cast<double>(cv::countNonZero(mask_)) / static_cast<double>(mask_.total());
}

double VisionWorker::update_motion(double moving_share) {
  motion_.at(motion_next_) = moving_share;
  motion_next_ = (motion_next_ + 1) % motion_.size();
  motion_level_ = std::reduce(motion_.begin(), motion_.end()) / static_cast<double>(motion_.size());
  return motion_level_;
}

double VisionWorker::motion() const { return motion_level_; }

double VisionWorker::sharpness() {
  cv::Laplacian(gray_, laplacian_, CV_32F);
  cv::Scalar mean;
  cv::Scalar stddev;
  cv::meanStdDev(laplacian_, mean, stddev);
  return stddev.val[0] * stddev.val[0];
}

SceneStart VisionWorker::start_scene(std::int64_t t_ms, Transition transition, double diff,
                                     double window) {
  phase_ = Transitioning{};
  return {
      .scene_id = ++scene_id_,
      .t_ms = t_ms,
      .transition = transition,
      .diff_ratio = diff,
      .window_diff_ratio = window,
  };
}

std::optional<SceneEvent> VisionWorker::settle(Frame& frame, double motion) {
  if (motion >= thresholds_.motion_ratio) {
    phase_ = Transitioning{};
    return std::nullopt;
  }
  const std::int64_t t_ms = frame.t_ms;
  const Keyframe current{.t_ms = t_ms, .sharpness = sharpness()};
  auto* settling = std::get_if<Settling>(&phase_);
  if (settling == nullptr) {
    phase_ = Settling{.quiet_since_ms = t_ms, .best = current};
    std::swap(frame.bgr, keyframe_image_);
    return std::nullopt;
  }
  if (current.sharpness > settling->best.sharpness) {
    settling->best = current;
    std::swap(frame.bgr, keyframe_image_);
  }
  if (t_ms - settling->quiet_since_ms < thresholds_.stable_ms) {
    return std::nullopt;
  }
  const SceneStable stable{.scene_id = scene_id_, .t_ms = t_ms, .keyframe = settling->best};
  phase_ = Stable{.since_ms = settling->quiet_since_ms};
  return stable;
}

std::optional<std::int64_t> VisionWorker::window_start_ms() const {
  if (std::cmp_less(frames_seen_, past_.size())) {
    return std::nullopt;
  }
  return past_.at(past_next_).t_ms;
}

std::optional<SceneStable> VisionWorker::finish(Frame& last) {
  if (frames_seen_ == 0 || std::holds_alternative<Stable>(phase_)) {
    return std::nullopt;
  }
  Keyframe keyframe;
  if (const auto* settling = std::get_if<Settling>(&phase_)) {
    keyframe = settling->best;
  } else {
    // Transitioning: process() kept no image, so `last` still holds the frame gray_ came from.
    keyframe = {.t_ms = last.t_ms, .sharpness = sharpness()};
    std::swap(last.bgr, keyframe_image_);
  }
  phase_ = Stable{.since_ms = last.t_ms};
  return SceneStable{.scene_id = scene_id_, .t_ms = last.t_ms, .keyframe = keyframe};
}

void VisionWorker::take_keyframe(cv::Mat& image) { std::swap(image, keyframe_image_); }

std::optional<SceneEvent> VisionWorker::process(Frame& frame) {
  downscale(frame.bgr);
  std::optional<SceneEvent> event;
  if (frames_seen_ == 0) {
    event = start_scene(frame.t_ms, Transition::kStart, 0, 0);
  } else {
    const cv::Mat& previous = past_.at((past_next_ + past_.size() - 1) % past_.size()).gray;
    const double motion = update_motion(changed_share(previous, thresholds_.motion_pixel_delta));
    const double diff = changed_share(previous, thresholds_.change_pixel_delta);
    const std::optional<std::int64_t> window_start = window_start_ms();
    const double window =
        window_start ? changed_share(past_.at(past_next_).gray, thresholds_.change_pixel_delta) : 0;
    const auto* stable = std::get_if<Stable>(&phase_);
    if (!std::holds_alternative<Transitioning>(phase_) && diff > thresholds_.cut_ratio) {
      event = start_scene(frame.t_ms, Transition::kCut, diff, window);
    } else if (stable == nullptr) {
      event = settle(frame, motion);
    } else if (window_start && *window_start >= stable->since_ms &&
               window > thresholds_.window_ratio) {
      event = start_scene(frame.t_ms, Transition::kGradual, diff, window);
    }
  }
  Past& slot = past_.at(past_next_);
  gray_.copyTo(slot.gray);
  slot.t_ms = frame.t_ms;
  past_next_ = (past_next_ + 1) % past_.size();
  ++frames_seen_;
  return event;
}

}  // namespace democue
