#include "democue/ocr_worker.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/picture.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/vision.h"

namespace democue {

namespace {

std::int64_t to_ms(SessionTime t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(t).count();
}

}  // namespace

OcrRequestQueue::OcrRequestQueue(SessionLog& log, PipelineMetrics& metrics, Backpressure policy)
    : log_(log), metrics_(metrics), policy_(policy) {}

void OcrRequestQueue::drop_oldest(OcrDropReason reason) {
  log_.record(OcrDropped{.scene_id = slots_.at(head_).scene_id, .reason = reason});
  auto& counter = reason == OcrDropReason::kQueueFull ? metrics_.ocr_dropped_queue_full
                                                      : metrics_.ocr_dropped_superseded;
  counter.fetch_add(1, std::memory_order_relaxed);
  head_ = (head_ + 1) % slots_.size();
  --count_;
}

void OcrRequestQueue::push(OcrRequest& request) {
  {
    std::unique_lock lock(mutex_);
    if (policy_ == Backpressure::kBlock) {
      not_full_.wait(lock, [&] { return count_ < slots_.size() || closed_; });
      if (closed_) {
        return;  // the OCR worker has stopped on an error, which its caller reports
      }
    } else if (count_ == slots_.size()) {
      drop_oldest(OcrDropReason::kQueueFull);
    }
    std::swap(slots_.at((head_ + count_) % slots_.size()), request);
    ++count_;
  }
  not_empty_.notify_one();
}

void OcrRequestQueue::cancel_before(std::int64_t scene_id) {
  if (policy_ == Backpressure::kBlock) {
    return;
  }
  const std::scoped_lock lock(mutex_);
  // Requests are queued in scene order, so the stale ones are at the front.
  while (count_ > 0 && slots_.at(head_).scene_id < scene_id) {
    drop_oldest(OcrDropReason::kSuperseded);
  }
}

bool OcrRequestQueue::pop(OcrRequest& request) {
  std::unique_lock lock(mutex_);
  not_empty_.wait(lock, [&] { return count_ > 0 || closed_; });
  if (count_ == 0) {
    return false;
  }
  std::swap(slots_.at(head_), request);
  head_ = (head_ + 1) % slots_.size();
  --count_;
  lock.unlock();
  not_full_.notify_one();
  return true;
}

void OcrRequestQueue::close() {
  {
    const std::scoped_lock lock(mutex_);
    closed_ = true;
  }
  not_empty_.notify_all();
  not_full_.notify_all();
}

std::size_t OcrRequestQueue::size() const {
  const std::scoped_lock lock(mutex_);
  return count_;
}

OcrRequester::OcrRequester(OcrRequestQueue& queue, std::optional<double> speed)
    : queue_(queue), speed_(speed) {}

void OcrRequester::on_scene_event(const SceneEvent& event, VisionWorker& worker) {
  if (const auto* scene = std::get_if<SceneStart>(&event)) {
    scene_start_ms_.reset();
    if (speed_) {
      scene_start_ms_ = std::llround(static_cast<double>(scene->t_ms) / *speed_);
    }
    queue_.cancel_before(scene->scene_id);
    return;
  }
  const auto& stable = std::get<SceneStable>(event);
  request_.scene_id = stable.scene_id;
  request_.scene_start_ms = scene_start_ms_;
  request_.keyframe_t_ms = stable.keyframe.t_ms;
  worker.take_keyframe(request_.bgr);
  queue_.push(request_);
}

void run_ocr_worker(OcrRequestQueue& queue, OcrEngine& engine, PictureEncoder& pictures,
                    const SessionClock& clock, SessionLog& log) {
  OcrRequest request;
  while (queue.pop(request)) {
    const SessionTime start = clock.now();
    const std::vector<Quad> boxes = engine.detect(request.bgr);
    const SessionTime detected = clock.now();
    std::vector<OcrBlock> blocks = engine.recognize(request.bgr, boxes);
    const SessionTime recognized = clock.now();
    const PictureScores scores = pictures.score(request.bgr);
    const SessionTime done = clock.now();
    log.record(OcrReady{
        .scene_id = request.scene_id,
        .keyframe_t_ms = request.keyframe_t_ms,
        .image = request.bgr.size(),
        .t_ms = to_ms(done),
        .latency_ms = request.scene_start_ms ? std::optional(to_ms(done) - *request.scene_start_ms)
                                             : std::nullopt,
        .detect_ms = to_ms(detected - start),
        .recognize_ms = to_ms(recognized - detected),
        .picture_ms = to_ms(done - recognized),
        .blocks = std::move(blocks),
        .pictures = scores,
    });
  }
}

}  // namespace democue
