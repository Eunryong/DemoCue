#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <opencv2/core.hpp>
#include <optional>
#include <vector>

#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/picture.h"
#include "democue/session_clock.h"
#include "democue/vision.h"

namespace democue {

class SessionLog;

// Pending OCR requests; more would only OCR screens that are already gone (design.md 9.2).
inline constexpr std::size_t kOcrRequestQueueCapacity = 2;

// Full-frame OCR of one stable scene (design.md 4.2).
struct OcrRequest {
  std::int64_t scene_id = 0;
  // Session time of the scene start; ocr_latency_ms counts from here (design.md 9.4 P2). Unknown
  // when frames are not paced against the session clock (speed=max).
  std::optional<std::int64_t> scene_start_ms;
  std::int64_t keyframe_t_ms = 0;
  cv::Mat bgr;  // the keyframe at source resolution
};

// The OCR of a stable scene finished (design.md 6.1 ocr_status=ready, ocr_latency_ms, ocr_blocks),
// with the keyframe's picture scores (docs/decisions/picture-encoder.md).
struct OcrReady {
  std::int64_t scene_id = 0;
  std::int64_t keyframe_t_ms = 0;
  cv::Size image;                          // keyframe size the boxes refer to
  std::int64_t t_ms = 0;                   // session time when the result was ready
  std::optional<std::int64_t> latency_ms;  // t_ms minus the scene start, when that is known
  std::int64_t detect_ms = 0;
  std::int64_t recognize_ms = 0;
  std::int64_t picture_ms = 0;
  std::vector<OcrBlock> blocks;  // in detection order
  PictureScores pictures;        // the same keyframe scored for each picture class
};

enum class OcrDropReason : std::uint8_t { kQueueFull, kSuperseded };

// A stable scene's request was dropped before OCR (design.md 9.3, ocr_status=dropped).
struct OcrDropped {
  std::int64_t scene_id = 0;
  OcrDropReason reason = OcrDropReason::kQueueFull;
};

// Fixed-capacity FIFO from T2 to T3. Under kDropOldest (real time, design.md 9.3) a full queue
// drops its oldest request and a new scene cancels the pending requests of earlier scenes; every
// drop is counted in metrics and logged for its scene. Under kBlock (offline, design.md 9.7) push
// waits for room and nothing is dropped or cancelled. Requests are swapped in and out like
// FrameQueue, so keyframe buffers circulate instead of being copied.
class OcrRequestQueue {
 public:
  OcrRequestQueue(SessionLog& log, PipelineMetrics& metrics, Backpressure policy);

  // Takes `request` and leaves a spare buffer in it. Waits for room only under kBlock; once the
  // queue is closed the request is not taken, so T2 cannot wait on a worker that has stopped.
  void push(OcrRequest& request);

  // Drops the pending requests of scenes before `scene_id`; does nothing under kBlock.
  void cancel_before(std::int64_t scene_id);

  // Waits for the oldest request and swaps it into `request`. Returns false once closed and empty.
  bool pop(OcrRequest& request);

  // Ends the stream; pop still returns the requests already queued, push takes no more.
  void close();

  // Number of pending requests.
  [[nodiscard]] std::size_t size() const;

 private:
  void drop_oldest(OcrDropReason reason);

  SessionLog& log_;
  PipelineMetrics& metrics_;
  const Backpressure policy_;
  // Guards slots_, head_, count_ and closed_.
  mutable std::mutex mutex_;
  std::condition_variable not_empty_;
  std::condition_variable not_full_;
  std::array<OcrRequest, kOcrRequestQueueCapacity> slots_;  // ring, like FrameQueue
  std::size_t head_ = 0;
  std::size_t count_ = 0;
  bool closed_ = false;
};

// T2's side of OCR (design.md 4.2): a new scene cancels the pending requests of earlier scenes, and
// a stable scene queues its keyframe.
class OcrRequester {
 public:
  // `speed` is the playback rate that maps frame times to session time (FileVideoSource);
  // nullopt is speed=max, where the scene start has no session time.
  OcrRequester(OcrRequestQueue& queue, std::optional<double> speed);
  OcrRequester(const OcrRequester&) = delete;
  OcrRequester& operator=(const OcrRequester&) = delete;
  OcrRequester(OcrRequester&&) = delete;
  OcrRequester& operator=(OcrRequester&&) = delete;
  ~OcrRequester() = default;

  // Acts on an event that `worker` just returned.
  void on_scene_event(const SceneEvent& event, VisionWorker& worker);

 private:
  OcrRequestQueue& queue_;
  std::optional<double> speed_;
  std::optional<std::int64_t> scene_start_ms_;
  OcrRequest request_;  // its buffer circulates through the queue
};

// T3 (design.md 5.4): OCRs and scores the pictures of each request until the queue is closed and
// empty, and logs every result with its latency. Pictures ride on the OCR request because they
// need the same stable keyframe and the queue already decides which keyframes are worth reading.
void run_ocr_worker(OcrRequestQueue& queue, OcrEngine& engine, PictureEncoder& pictures,
                    const SessionClock& clock, SessionLog& log);

}  // namespace democue
