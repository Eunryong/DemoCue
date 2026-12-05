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

constexpr int kLongSide = 640;            // design.md 5.3 (draft)
constexpr std::size_t kMotionFrames = 5;  // motion average over about 170 ms at 30 fps
// Preallocated ring covering window_ms (700 ms) up to 60 fps without per-frame allocation.
constexpr std::size_t kMaxWindowFrames = 64;
constexpr double kMaxPixel = 255;
// Exclude the bottom 15% subtitle band (src/compare/src/screen.cpp kSubtitleBand = 0.85) so
// subtitle text changes are not mistaken for in-app visual motion.
constexpr double kContentHeightShare = 0.85;
// Above H.264 compression jitter (~4-10) so only genuine visual actions register.
constexpr int kActionPixelDelta = 16;
constexpr double kActionMotionRatio = 0.002;
constexpr std::int64_t kActionGapMs = 300;

cv::Rect scale_box(const cv::Rect& box, cv::Size from, cv::Size to) {
  const double sx = static_cast<double>(to.width) / static_cast<double>(from.width);
  const double sy = static_cast<double>(to.height) / static_cast<double>(from.height);
  const int x0 = static_cast<int>(std::floor(box.x * sx));
  const int y0 = static_cast<int>(std::floor(box.y * sy));
  const int x1 = static_cast<int>(std::ceil((box.x + box.width) * sx));
  const int y1 = static_cast<int>(std::ceil((box.y + box.height) * sy));
  return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}

}  // namespace

VisionWorker::VisionWorker(const SceneThresholds& thresholds)
    : thresholds_(thresholds), motion_(kMotionFrames, 0.0), past_(kMaxWindowFrames) {}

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
  flush_motion();
  phase_ = Transitioning{};
  scene_started_ms_ = t_ms;
  return {
      .scene_id = ++scene_id_,
      .t_ms = t_ms,
      .transition = transition,
      .diff_ratio = diff,
      .window_diff_ratio = window,
  };
}

std::optional<SceneEvent> VisionWorker::settle(Frame& frame, double motion) {
  const std::int64_t t_ms = frame.t_ms;
  if (motion >= thresholds_.motion_ratio) {
    const std::int64_t cap_ms = std::max(thresholds_.max_unstable_ms, thresholds_.stable_ms);
    if (thresholds_.max_unstable_ms > 0 && t_ms - scene_started_ms_ >= cap_ms) {
      const Keyframe current{.t_ms = t_ms, .sharpness = sharpness()};
      std::swap(frame.bgr, keyframe_image_);
      phase_ = Stable{.since_ms = t_ms};
      return SceneStable{.scene_id = scene_id_, .t_ms = t_ms, .keyframe = current};
    }
    phase_ = Transitioning{};
    return std::nullopt;
  }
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

const VisionWorker::Past* VisionWorker::window_reference(std::int64_t now_ms) const {
  const auto stored = static_cast<std::size_t>(
      std::min<std::int64_t>(frames_seen_, static_cast<std::int64_t>(past_.size())));
  for (std::size_t offset = 1; offset <= stored; ++offset) {
    const std::size_t idx = (past_next_ + past_.size() - offset) % past_.size();
    const Past& slot = past_.at(idx);
    if (now_ms - slot.t_ms >= thresholds_.window_ms) {
      return &slot;
    }
  }
  return nullptr;
}

void VisionWorker::flush_motion() {
  if (active_motion_) {
    completed_motion_ = active_motion_;
    active_motion_.reset();
  }
}

void VisionWorker::track_motion(const cv::Mat& previous, std::int64_t t_ms, cv::Size source_size) {
  cv::absdiff(gray_, previous, diff_);
  cv::threshold(diff_, mask_, kActionPixelDelta, kMaxPixel, cv::THRESH_BINARY);
  const int content_h =
      std::max(1, static_cast<int>(std::lround(mask_.rows * kContentHeightShare)));
  const cv::Mat content = mask_(cv::Rect{0, 0, mask_.cols, content_h});
  const double ratio =
      static_cast<double>(cv::countNonZero(content)) / static_cast<double>(content.total());
  if (ratio >= kActionMotionRatio) {
    const cv::Rect box = scale_box(cv::boundingRect(content), gray_.size(), source_size);
    if (!active_motion_) {
      active_motion_ = SceneMotion{
          .scene_id = scene_id_,
          .t_start_ms = t_ms,
          .t_end_ms = t_ms,
          .peak_ratio = ratio,
          .box = box,
      };
    } else {
      active_motion_->t_end_ms = t_ms;
      active_motion_->peak_ratio = std::max(active_motion_->peak_ratio, ratio);
      active_motion_->box |= box;
    }
    return;
  }
  if (active_motion_ && t_ms - active_motion_->t_end_ms >= kActionGapMs) {
    flush_motion();
  }
}

std::optional<SceneStable> VisionWorker::finish(Frame& last) {
  flush_motion();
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

std::optional<SceneMotion> VisionWorker::take_motion() {
  const std::optional<SceneMotion> out = completed_motion_;
  completed_motion_.reset();
  return out;
}

std::optional<SceneEvent> VisionWorker::process(Frame& frame) {
  completed_motion_.reset();
  const cv::Size source_size = frame.bgr.size();
  downscale(frame.bgr);
  std::optional<SceneEvent> event;
  if (frames_seen_ == 0) {
    event = start_scene(frame.t_ms, Transition::kStart, 0, 0);
  } else {
    const cv::Mat& previous = past_.at((past_next_ + past_.size() - 1) % past_.size()).gray;
    const double motion = update_motion(changed_share(previous, thresholds_.motion_pixel_delta));
    const double diff = changed_share(previous, thresholds_.change_pixel_delta);
    const Past* window_ref = window_reference(frame.t_ms);
    const double window =
        window_ref != nullptr ? changed_share(window_ref->gray, thresholds_.change_pixel_delta) : 0;
    const auto* stable = std::get_if<Stable>(&phase_);
    if (!std::holds_alternative<Transitioning>(phase_) && diff > thresholds_.cut_ratio) {
      event = start_scene(frame.t_ms, Transition::kCut, diff, window);
    } else if (stable == nullptr) {
      event = settle(frame, motion);
    } else if (window_ref != nullptr && window_ref->t_ms >= stable->since_ms &&
               window > thresholds_.window_ratio) {
      event = start_scene(frame.t_ms, Transition::kGradual, diff, window);
    }
    if (std::holds_alternative<Stable>(phase_) && !event) {
      track_motion(previous, frame.t_ms, source_size);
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
