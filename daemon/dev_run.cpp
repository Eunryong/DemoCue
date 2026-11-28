#include "dev_run.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <iostream>
#include <mutex>
#include <opencv2/core.hpp>
#include <optional>
#include <stop_token>
#include <thread>
#include <variant>

#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/ocr_worker.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/sources.h"
#include "democue/vision.h"

namespace democue::dev {

namespace {

constexpr std::chrono::seconds kMetricsInterval{1};  // design.md 9.5

// T2: one frame at a time; the measured time covers analysis and queuing events and OCR requests.
void run_vision(FrameQueue& frames, OcrRequestQueue& ocr, SessionLog& log, PipelineMetrics& metrics,
                const SessionClock& clock) {
  VisionWorker worker;
  Frame frame;
  OcrRequest request;
  std::int64_t scene_start_ms = 0;
  while (frames.pop(frame)) {
    const SessionTime start = clock.now();
    if (const auto event = worker.process(frame)) {
      log.record(*event);
      if (const auto* scene = std::get_if<SceneStart>(&*event)) {
        scene_start_ms = scene->t_ms;
        ocr.cancel_before(scene->scene_id);
      } else {
        const auto& stable = std::get<SceneStable>(*event);
        request.scene_id = stable.scene_id;
        request.scene_start_ms = scene_start_ms;
        request.keyframe_t_ms = stable.keyframe.t_ms;
        worker.take_keyframe(request.bgr);
        ocr.push(request);
      }
    }
    metrics.frames_processed.fetch_add(1, std::memory_order_relaxed);
    metrics.vision.record(clock.now() - start);
  }
}

// Runs `body` and keeps its exception for the caller to rethrow once the pipeline has stopped.
template <class Body>
void keep_error(std::exception_ptr& error, Body body) {
  try {
    body();
  } catch (...) {
    error = std::current_exception();
  }
}

}  // namespace

void run_dev_run(const DevRunArgs& args) {
  PipelineMetrics metrics;
  FileVideoSource source(args.input, args.speed);
  // speed=max must not lose frames, so the decoder waits instead (design.md 9.7).
  FrameQueue frames(kFrameQueueCapacity,
                    args.speed ? Backpressure::kDropOldest : Backpressure::kBlock,
                    source.frame_size());
  OnnxRuntimeOcrEngine engine(args.models);
  // The first detection allocates the network's buffers; keep that out of the first scene.
  engine.detect(cv::Mat::zeros(source.frame_size(), CV_8UC3));
  SessionLog log(args.log_dir, metrics);
  OcrRequestQueue ocr(log, metrics);
  SteadySessionClock clock;
  std::exception_ptr log_error;
  std::exception_ptr ocr_error;
  {
    // T6: the only thread that writes log files. Stopping wakes it at once, so the summary's
    // duration ends with the input rather than at the next tick.
    const std::jthread metrics_thread([&](const std::stop_token& stop) {
      // Only for tick's wait; it guards no data.
      std::mutex mutex;
      std::condition_variable_any tick;
      std::unique_lock lock(mutex);
      keep_error(log_error, [&] {
        for (SessionTime next = kMetricsInterval;; next += kMetricsInterval) {
          tick.wait_for(lock, stop, next - clock.now(), [] { return false; });
          if (stop.stop_requested()) {
            return;
          }
          log.write_metrics(clock.now(), frames.size(), ocr.size());
        }
      });
    });
    std::jthread ocr_thread(
        [&] { keep_error(ocr_error, [&] { run_ocr_worker(ocr, engine, clock, log); }); });
    std::jthread vision_thread([&] { run_vision(frames, ocr, log, metrics, clock); });
    source.start(frames, clock, metrics);
    vision_thread.join();
    ocr.close();
    ocr_thread.join();
  }
  for (const std::exception_ptr& error : {log_error, ocr_error}) {
    if (error) {
      std::rethrow_exception(error);
    }
  }
  const SessionTime end = clock.now();
  log.write_metrics(end, frames.size(), ocr.size());
  log.write_summary(end);
  std::cout << "frames_processed\t" << metrics.frames_processed.load() << "\nframes_dropped\t"
            << metrics.frames_dropped_queue_full.load() << "\nocr_dropped\t"
            << metrics.ocr_dropped_queue_full.load() + metrics.ocr_dropped_superseded.load()
            << "\nlog_dir\t" << args.log_dir.string() << '\n';
}

}  // namespace democue::dev
