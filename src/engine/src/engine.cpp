#include "democue/engine.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <opencv2/core.hpp>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "democue/asr.h"
#include "democue/audio_ring.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/morphs.h"
#include "democue/ocr.h"
#include "democue/ocr_worker.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/sources.h"
#include "democue/state_store.h"
#include "democue/vision.h"

namespace democue {

namespace {

// speed=max must not lose a frame, a stable scene, a scene record or audio, so every queue
// waits for room instead (design.md 9.7).
Backpressure backpressure(const std::optional<double>& speed) {
  return speed ? Backpressure::kDropOldest : Backpressure::kBlock;
}

// Runs `open` and reports its failure as an EngineError of `kind`. OpenCV and ONNX Runtime throw
// their own std::exception types, not std::runtime_error.
template <class Open>
auto opened(EngineError::Kind kind, Open open) -> decltype(open()) {
  try {
    return open();
  } catch (const std::exception& e) {
    throw EngineError(kind, e.what());
  }
}

// T2: one frame at a time; the measured time covers analysis and queuing events and OCR requests.
void run_vision(FrameQueue& frames, OcrRequester& ocr, SessionLog& log, PipelineMetrics& metrics,
                const SessionClock& clock) {
  VisionWorker worker;
  Frame frame;
  while (frames.pop(frame)) {
    const SessionTime start = clock.now();
    if (const auto event = worker.process(frame)) {
      log.record(*event);
      ocr.on_scene_event(*event, worker);
    }
    if (const auto motion = worker.take_motion()) {
      log.record(*motion);
    }
    metrics.motion_level.store(static_cast<float>(worker.motion()), std::memory_order_relaxed);
    metrics.frames_processed.fetch_add(1, std::memory_order_relaxed);
    metrics.vision.record(clock.now() - start);
  }
  // A failed pop leaves `frame` as the last frame processed.
  if (const std::optional<SceneStable> last = worker.finish(frame)) {
    log.record(*last);
    ocr.on_scene_event(*last, worker);
  }
  if (const auto motion = worker.take_motion()) {
    log.record(*motion);
  }
}

}  // namespace

EngineError::EngineError(Kind kind, const std::string& message)
    : std::runtime_error(message), kind_(kind) {}

EngineError::Kind EngineError::kind() const { return kind_; }

// NOLINTBEGIN(misc-non-private-member-variables-in-classes): private to Engine and its threads

// T1, T2 and T3.
struct Engine::Video {
  Video(const EngineConfig& config, Engines& engines, SessionLog& log, PipelineMetrics& metrics)
      : source(opened(EngineError::Kind::kSourceUnavailable,
                      [&] { return FileVideoSource(config.video, config.speed); })),
        frames(kFrameQueueCapacity, backpressure(config.speed), source.frame_size()),
        ocr_engine(std::move(engines.ocr)),
        picture_encoder(std::move(engines.picture)),
        ocr(log, metrics, backpressure(config.speed)),
        requester(ocr, config.speed) {
    // The first run allocates each network's buffers; keep that out of the first scene.
    opened(EngineError::Kind::kModelLoadFailed, [&] {
      const cv::Mat blank = cv::Mat::zeros(source.frame_size(), CV_8UC3);
      ocr_engine->detect(blank);
      picture_encoder->score(blank);
    });
  }

  FileVideoSource source;
  FrameQueue frames;
  std::unique_ptr<OcrEngine> ocr_engine;
  std::unique_ptr<PictureEncoder> picture_encoder;
  OcrRequestQueue ocr;
  OcrRequester requester;
};

// T4 and T5. The source comes after the ring, so its thread is joined before the ring goes.
struct Engine::Audio {
  Audio(const EngineConfig& config, Transcribe transcribe, std::optional<TagMorphs> tag_morphs,
        SessionLog& log, PipelineMetrics& metrics)
      : ring(config.speed ? AudioBackpressure::kDrop : AudioBackpressure::kBlock),
        source(opened(EngineError::Kind::kSourceUnavailable,
                      [&] {
                        return FileAudioSource(config.audio.value_or(config.video), config.speed,
                                               config.audio_offset_ms);
                      })),
        worker(ring, log, metrics, std::move(transcribe),
               {
                   .speed = config.speed,
                   .intents = config.intents,
                   .tag_morphs = std::move(tag_morphs),
               }) {}

  AudioRing ring;
  FileAudioSource source;
  AsrWorker worker;
};
// NOLINTEND(misc-non-private-member-variables-in-classes)

Engine::Engine(const EngineConfig& config, Engines engines)
    : speed_(config.speed), log_(config.log_dir, metrics_, backpressure(config.speed)) {
  assert(engines.ocr || engines.transcribe);
  assert(!engines.ocr == !engines.picture);
  if (engines.ocr) {
    video_ = std::make_unique<Video>(config, engines, log_, metrics_);
  }
  if (engines.transcribe) {
    audio_ = std::make_unique<Audio>(config, std::move(*engines.transcribe),
                                     std::move(engines.tag_morphs), log_, metrics_);
  }
}

void Engine::stop_inputs() {
  if (video_) {
    video_->source.stop();
  }
  if (audio_) {
    audio_->source.stop();
  }
}

Engine::~Engine() {
  stop_inputs();
  for (std::jthread* worker : {&vision_, &ocr_, &asr_}) {
    if (worker->joinable()) {
      worker->join();
    }
  }
  log_.close();
}

// A thread boundary: the error goes to the store, where queries see it, and to stop.
template <class Body>
void Engine::guard(Body body) {
  try {
    body();
  } catch (const std::exception& e) {
    {
      const std::scoped_lock lock(mutex_);
      if (!error_) {
        error_ = std::current_exception();
      }
    }
    store_.close(e.what());
  }
}

void Engine::worker_done() {
  {
    const std::scoped_lock lock(mutex_);
    --running_;
  }
  workers_done_.notify_all();
}

void Engine::start(SessionClock& clock) {
  clock_ = &clock;
  running_ = (video_ ? 2 : 0) + (audio_ ? 1 : 0);
  journal_ = std::jthread([this] { guard([this] { run_journal(log_, store_, metrics_); }); });
  metrics_thread_ =
      std::jthread([this](const std::stop_token& stop) { guard([&] { run_metrics(stop); }); });
  if (video_) {
    Video& v = *video_;
    ocr_ = std::jthread([this, &v] {
      guard([&] { run_ocr_worker(v.ocr, *v.ocr_engine, *v.picture_encoder, *clock_, log_); });
      v.ocr.close();  // so T2 at speed=max does not wait for room after a failed OCR
      worker_done();
    });
    vision_ = std::jthread([this, &v] {
      guard([&] { run_vision(v.frames, v.requester, log_, metrics_, *clock_); });
      v.frames.close();  // so T1 at speed=max does not wait for room after a failed T2
      v.ocr.close();     // T3 answers what is queued, then ends
      worker_done();
    });
    v.source.start(v.frames, clock, metrics_);
  }
  if (audio_) {
    asr_ = std::jthread([this] {
      guard([this] { audio_->worker.run(*clock_); });
      audio_->ring.stop_reading();  // so T4 at speed=max does not wait for room after a failed T5
      worker_done();
    });
    audio_->source.start(audio_->ring, clock, metrics_);
  }
}

const StateStore& Engine::store() const { return store_; }

SessionLog& Engine::log() { return log_; }

void Engine::wait_input_end() {
  std::unique_lock lock(mutex_);
  workers_done_.wait(lock, [this] { return running_ == 0; });
}

void Engine::write_metrics(SessionTime now) {
  log_.write_metrics(now, video_ ? video_->frames.size() : 0, video_ ? video_->ocr.size() : 0);
}

// T6. Stopping wakes it at once, so the summary's duration ends with the input rather than at the
// next tick.
void Engine::run_metrics(const std::stop_token& stop) {
  // Only for tick's wait; it guards no data.
  std::mutex mutex;
  std::condition_variable_any tick;
  std::unique_lock lock(mutex);
  for (;;) {
    const SessionTime now = clock_->now();
    tick.wait_for(lock, stop, next_metrics_tick(now) - now, [] { return false; });
    if (stop.stop_requested()) {
      return;
    }
    write_metrics(clock_->now());
  }
}

SessionSummary Engine::stop(std::chrono::milliseconds drain) {
  assert(clock_ != nullptr);
  const std::scoped_lock stopping(stop_mutex_);
  stop_inputs();
  std::unique_lock lock(mutex_);
  if (!workers_done_.wait_for(lock, drain, [this] { return running_ == 0; })) {
    SessionSummary so_far = log_.summary(clock_->now());
    so_far.report_ready = false;
    return so_far;
  }
  lock.unlock();
  return finish();
}

// After the workers: T7 writes the last batch, T6 stops, then the summary.
SessionSummary Engine::finish() {
  if (!summary_) {
    if (journal_.joinable()) {
      log_.close();
      journal_.join();
      metrics_thread_.request_stop();
      metrics_thread_.join();
    }
    // Every thread that could set error_ has ended.
    if (error_) {
      std::rethrow_exception(error_);
    }
    const SessionTime end = clock_->now();
    write_metrics(end);
    summary_ = log_.summary(end);
    summary_->speed = speed_;
    log_.write_summary(*summary_);
    store_.close(std::nullopt);
  }
  return *summary_;
}

}  // namespace democue
