#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <opencv2/core.hpp>
#include <vector>

#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/session_clock.h"

namespace democue {

class SessionLog;

// Pending OCR requests; more would only OCR screens that are already gone (design.md 9.2).
inline constexpr std::size_t kOcrRequestQueueCapacity = 2;

// Full-frame OCR of one stable scene (design.md 4.2).
struct OcrRequest {
  std::int64_t scene_id = 0;
  std::int64_t scene_start_ms = 0;  // ocr_latency_ms counts from here (design.md 9.4 P2)
  std::int64_t keyframe_t_ms = 0;
  cv::Mat bgr;  // the keyframe at source resolution
};

// The OCR of a stable scene finished (design.md 6.1 ocr_status=ready, ocr_latency_ms, ocr_blocks).
struct OcrReady {
  std::int64_t scene_id = 0;
  std::int64_t keyframe_t_ms = 0;
  std::int64_t t_ms = 0;        // session time when the result was ready
  std::int64_t latency_ms = 0;  // t_ms minus the scene start
  std::int64_t detect_ms = 0;
  std::int64_t recognize_ms = 0;
  std::vector<OcrBlock> blocks;  // in detection order
};

enum class OcrDropReason : std::uint8_t { kQueueFull, kSuperseded };

// A stable scene's request was dropped before OCR (design.md 9.3, ocr_status=dropped).
struct OcrDropped {
  std::int64_t scene_id = 0;
  OcrDropReason reason = OcrDropReason::kQueueFull;
};

// Fixed-capacity FIFO from T2 to T3 with the real-time policy of design.md 9.3: a full queue drops
// its oldest request, and a new scene cancels the pending requests of earlier scenes. Every drop is
// counted in metrics and logged for its scene. Requests are swapped in and out like FrameQueue, so
// keyframe buffers circulate instead of being copied.
class OcrRequestQueue {
 public:
  OcrRequestQueue(SessionLog& log, PipelineMetrics& metrics);

  // Takes `request` and leaves a spare buffer in it. Never waits for room.
  void push(OcrRequest& request);

  // Drops the pending requests of scenes before `scene_id`.
  void cancel_before(std::int64_t scene_id);

  // Waits for the oldest request and swaps it into `request`. Returns false once closed and empty.
  bool pop(OcrRequest& request);

  // Ends the stream; pop still returns the requests already queued.
  void close();

  // Number of pending requests.
  [[nodiscard]] std::size_t size() const;

 private:
  void drop_oldest(OcrDropReason reason);

  SessionLog& log_;
  PipelineMetrics& metrics_;
  // Guards slots_, head_, count_ and closed_.
  mutable std::mutex mutex_;
  std::condition_variable not_empty_;
  std::array<OcrRequest, kOcrRequestQueueCapacity> slots_;  // ring, like FrameQueue
  std::size_t head_ = 0;
  std::size_t count_ = 0;
  bool closed_ = false;
};

// T3 (design.md 5.4): OCRs each request until the queue is closed and empty, and logs every result
// with its latency.
void run_ocr_worker(OcrRequestQueue& queue, OcrEngine& engine, const SessionClock& clock,
                    SessionLog& log);

}  // namespace democue
