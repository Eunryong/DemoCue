#include "dev_run.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <mutex>
#include <opencv2/core.hpp>
#include <optional>
#include <span>
#include <stop_token>
#include <thread>

#include "democue/asr.h"
#include "democue/audio_ring.h"
#include "democue/compare/session_dir.h"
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

// T1, T2 and T3.
class VideoPath {
 public:
  VideoPath(const DevRunArgs& args, SessionLog& log, PipelineMetrics& metrics)
      : source_(args.input, args.speed),
        // speed=max must not lose frames, so the decoder waits instead (design.md 9.7).
        frames_(kFrameQueueCapacity, args.speed ? Backpressure::kDropOldest : Backpressure::kBlock,
                source_.frame_size()),
        engine_(args.models),
        // speed=max must not lose a stable scene, so T2 waits for room instead (design.md 9.7).
        ocr_(log, metrics, args.speed ? Backpressure::kDropOldest : Backpressure::kBlock),
        requester_(ocr_, args.speed) {
    // The first detection allocates the network's buffers; keep that out of the first scene.
    engine_.detect(cv::Mat::zeros(source_.frame_size(), CV_8UC3));
  }

  void start(SessionLog& log, PipelineMetrics& metrics, SessionClock& clock,
             std::exception_ptr& ocr_error) {
    // A failed OCR closes the queue, so T2 at speed=max does not wait for room forever.
    ocr_thread_ = std::jthread([&] {
      keep_error(ocr_error, [&] { run_ocr_worker(ocr_, engine_, clock, log); });
      ocr_.close();
    });
    vision_ = std::jthread([&] { run_vision(frames_, requester_, log, metrics, clock); });
    source_.start(frames_, clock, metrics);
  }
  // Returns once every frame has been analysed and every OCR request answered.
  void join() {
    vision_.join();
    ocr_.close();
    ocr_thread_.join();
  }
  [[nodiscard]] std::size_t frame_queue_depth() const { return frames_.size(); }
  [[nodiscard]] std::size_t ocr_queue_depth() const { return ocr_.size(); }

 private:
  FileVideoSource source_;
  FrameQueue frames_;
  OnnxRuntimeOcrEngine engine_;
  OcrRequestQueue ocr_;
  OcrRequester requester_;
  std::jthread ocr_thread_;
  std::jthread vision_;
};

// T4 and T5. The source comes after the ring, so its thread is joined before the ring goes.
class AudioPath {
 public:
  AudioPath(const DevRunArgs& args, WhisperModel& model, SessionLog& log, PipelineMetrics& metrics)
      : ring_(args.speed ? AudioBackpressure::kDrop : AudioBackpressure::kBlock),
        source_(args.audio.value_or(args.input), args.speed, args.audio_offset_ms),
        worker_(ring_, log, metrics,
                [&model](std::span<const float> pcm, std::int64_t origin_ms) {
                  return model.transcribe(pcm, origin_ms);
                },
                {.speed = args.speed, .intents = args.intents}) {}

  void start(PipelineMetrics& metrics, SessionClock& clock) {
    asr_ = std::jthread([this, &clock] { worker_.run(clock); });
    source_.start(ring_, clock, metrics);
  }
  // Returns once every utterance has been decoded and logged.
  void join() { asr_.join(); }

 private:
  AudioRing ring_;
  FileAudioSource source_;
  AsrWorker worker_;
  std::jthread asr_;
};

void write_metrics(SessionLog& log, const std::optional<VideoPath>& video, SessionTime now) {
  log.write_metrics(now, video ? video->frame_queue_depth() : 0,
                    video ? video->ocr_queue_depth() : 0);
}

// T6: writes metrics.jsonl. Stopping wakes it at once, so the summary's duration ends with the
// input rather than at the next tick.
void run_metrics(const std::stop_token& stop, SessionLog& log,
                 const std::optional<VideoPath>& video, const SessionClock& clock) {
  // Only for tick's wait; it guards no data.
  std::mutex mutex;
  std::condition_variable_any tick;
  std::unique_lock lock(mutex);
  for (;;) {
    const SessionTime now = clock.now();
    tick.wait_for(lock, stop, next_metrics_tick(now) - now, [] { return false; });
    if (stop.stop_requested()) {
      return;
    }
    write_metrics(log, video, clock.now());
  }
}

// T7: writes each event as soon as it is queued, until the log is closed.
void run_journal(SessionLog& log) {
  for (;;) {
    const bool open = log.wait_events();
    log.write_events();
    if (!open) {
      return;
    }
  }
}

// Runs the paths that exist until every input has been processed.
void play(std::optional<VideoPath>& video, std::optional<AudioPath>& audio, SessionLog& log,
          PipelineMetrics& metrics, SessionClock& clock, std::exception_ptr& ocr_error) {
  if (video) {
    video->start(log, metrics, clock, ocr_error);
  }
  if (audio) {
    audio->start(metrics, clock);
  }
  if (video) {
    video->join();
  }
  if (audio) {
    audio->join();
  }
}

}  // namespace

void run_dev_run(const DevRunArgs& args) {
  PipelineMetrics metrics;
  // Loaded before the session clock starts: loading takes seconds.
  std::optional<WhisperModel> model;
  if (args.model) {
    model.emplace(*args.model);
  }
  // speed=max must not lose a scene record, so T2 waits for the log lock (design.md 9.7).
  SessionLog log(args.log_dir, metrics,
                 args.speed ? Backpressure::kDropOldest : Backpressure::kBlock);
  // The logs were just truncated; a failed run must not leave an earlier analysis's inputs for
  // `dev report` to pair with them.
  compare::remove_analyze_inputs(args.log_dir);
  std::optional<VideoPath> video;
  if (!model || has_video(args.input)) {
    video.emplace(args, log, metrics);
  }
  std::optional<AudioPath> audio;
  if (model) {
    audio.emplace(args, *model, log, metrics);
  }
  SteadySessionClock clock;
  std::exception_ptr log_error;
  std::exception_ptr journal_error;
  std::exception_ptr ocr_error;
  {
    const std::jthread metrics_thread([&](const std::stop_token& stop) {
      keep_error(log_error, [&] { run_metrics(stop, log, video, clock); });
    });
    const std::jthread journal([&] { keep_error(journal_error, [&] { run_journal(log); }); });
    play(video, audio, log, metrics, clock, ocr_error);
    log.close();
  }
  for (const std::exception_ptr& error : {log_error, journal_error, ocr_error}) {
    if (error) {
      std::rethrow_exception(error);
    }
  }
  const SessionTime end = clock.now();
  write_metrics(log, video, end);
  log.write_summary(log.summary(end));
  std::cout << "frames_processed\t" << metrics.frames_processed.load() << "\nframes_dropped\t"
            << metrics.frames_dropped_queue_full.load() << "\nocr_dropped\t"
            << metrics.ocr_dropped_queue_full.load() + metrics.ocr_dropped_superseded.load()
            << "\naudio_dropped_samples\t" << metrics.audio_dropped_samples.load()
            << "\nasr_partial_skipped\t" << metrics.asr_partial_skipped.load()
            << "\nasr_audio_skipped_ms\t" << metrics.asr_audio_skipped_ms.load() << "\nlog_dir\t"
            << args.log_dir.string() << '\n';
}

}  // namespace democue::dev
