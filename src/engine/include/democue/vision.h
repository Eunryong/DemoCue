#pragma once

#include <cstdint>
#include <opencv2/core.hpp>
#include <optional>
#include <variant>
#include <vector>

#include "democue/frame_queue.h"
#include "democue/shared/log_names.h"

namespace democue {

// Scene-change and stability thresholds (design.md 5.3).
struct SceneThresholds {
  int motion_pixel_delta;  // |gray difference| above which a pixel counts as moving
  int change_pixel_delta;  // |gray difference| above which a pixel counts as changed
  double cut_ratio;        // T_cut: changed share vs the previous frame
  double window_ratio;     // changed share vs the frame window_ms earlier, for gradual changes
  double motion_ratio;     // T_motion: moving share averaged over the last frames
  std::int64_t stable_ms;  // quiet time before a scene is stable
  std::int64_t window_ms;  // time span for gradual-change comparison (independent of fps)
  std::int64_t max_unstable_ms;  // cap on staying un-OCRed during continuous animation or scroll
};

// Stage 2 measurement, docs/decisions/vision-p1.md.
inline constexpr SceneThresholds kSceneThresholds{
    // Low enough that every frame of a 0.5 s crossfade moves.
    .motion_pixel_delta = 4,
    // Far above 255/15, the largest per-frame step of a 0.5 s fade at 30 fps, so a fade never
    // looks like a cut; high enough that soft animation such as a mascot's shading rarely counts.
    .change_pixel_delta = 64,
    .cut_ratio = 0.30,
    .window_ratio = 0.02,
    .motion_ratio = 0.01,
    .stable_ms = 300,         // design.md 5.3 (draft): longer than common UI animations
    .window_ms = 700,         // 0.5 s crossfade plus margin (docs/decisions/vision-p1.md)
    .max_unstable_ms = 2000,  // emit a checkpoint keyframe if motion never settles
};

// A new scene (design.md 6.1 scene_id, t_start_ms, transition, transition_score).
struct SceneStart {
  std::int64_t scene_id = 0;
  std::int64_t t_ms = 0;
  Transition transition = Transition::kStart;
  double diff_ratio = 0;         // changed share vs the previous frame
  double window_diff_ratio = 0;  // changed share vs the frame 0.7 s earlier
};

struct Keyframe {
  std::int64_t t_ms = 0;
  double sharpness = 0;  // Laplacian variance of the downscaled gray frame
};

// The scene has been still for stable_ms (design.md 6.1 t_stable_ms, keyframe).
struct SceneStable {
  std::int64_t scene_id = 0;
  std::int64_t t_ms = 0;
  Keyframe keyframe;
};

// A span of visual motion inside a scene's non-subtitle content area.
struct SceneMotion {
  std::int64_t scene_id = 0;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
  double peak_ratio = 0;
  cv::Rect box;
};

using SceneEvent = std::variant<SceneStart, SceneStable>;

// Per-frame scene analysis of T2 (design.md 5.3): scene changes, motion, stability and keyframe.
// Subtitle boxes come with their consumer in stage 5; change regions wait for region re-OCR
// (docs/decisions/ocr-queue-p2.md).
class VisionWorker {
 public:
  explicit VisionWorker(const SceneThresholds& thresholds = kSceneThresholds);

  // Analyses the next frame and returns the scene event it caused, if any. The first frame starts
  // scene 0. The frame's image may be kept as the keyframe; a spare buffer is left in its place.
  std::optional<SceneEvent> process(Frame& frame);

  // The input ended or was stopped. A scene that is not yet stable would never be OCR'd, so it is
  // declared stable now: with the sharpest frame of its quiet span if it was settling, else with
  // `last`, the frame the last process() call was given, which may take its image. nullopt if no
  // frame was processed or the scene is already stable.
  std::optional<SceneStable> finish(Frame& last);

  // Swaps the keyframe image of the scene that just became stable into `image`, at source
  // resolution.
  void take_keyframe(cv::Mat& image);

  // Returns a completed in-scene visual motion span if one closed on the last process() or
  // finish() call.
  [[nodiscard]] std::optional<SceneMotion> take_motion();

  // Moving share of the frame averaged over the last frames, as of the last frame processed.
  [[nodiscard]] double motion() const;

 private:
  // A change is in progress; no scene can start until motion drops.
  struct Transitioning {};
  // Motion is low since quiet_since_ms; the scene is stable once that lasts stable_ms.
  struct Settling {
    std::int64_t quiet_since_ms;
    Keyframe best;
  };
  // Stable since since_ms. Window changes count only once the window lies inside this span, so
  // the tail of the transition that started the scene cannot start another.
  struct Stable {
    std::int64_t since_ms;
  };
  using Phase = std::variant<Transitioning, Settling, Stable>;

  struct Past {
    std::int64_t t_ms = 0;
    cv::Mat gray;
  };

  void downscale(const cv::Mat& bgr);
  [[nodiscard]] double changed_share(const cv::Mat& reference, int pixel_delta);
  double update_motion(double moving_share);
  [[nodiscard]] double sharpness();
  SceneStart start_scene(std::int64_t t_ms, Transition transition, double diff, double window);
  std::optional<SceneEvent> settle(Frame& frame, double motion);
  [[nodiscard]] const Past* window_reference(std::int64_t now_ms) const;
  void track_motion(const cv::Mat& previous, std::int64_t t_ms, cv::Size source_size);
  void flush_motion();

  SceneThresholds thresholds_;
  Phase phase_ = Transitioning{};
  std::int64_t scene_id_ = -1;
  std::int64_t scene_started_ms_ = 0;
  std::optional<SceneMotion> active_motion_;
  std::optional<SceneMotion> completed_motion_;
  std::vector<double> motion_;  // ring of recent moving shares
  std::size_t motion_next_ = 0;
  double motion_level_ = 0;  // average of motion_
  std::vector<Past> past_;   // ring of recent gray frames; past_[past_next_] is the oldest
  std::size_t past_next_ = 0;
  std::int64_t frames_seen_ = 0;
  cv::Mat keyframe_image_;  // source frame of the best keyframe so far; swapped, never copied
  cv::Mat small_;           // buffers reused across frames
  cv::Mat gray_;
  cv::Mat diff_;
  cv::Mat mask_;
  cv::Mat laplacian_;
};

}  // namespace democue
