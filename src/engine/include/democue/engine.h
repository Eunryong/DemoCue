#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "democue/asr.h"
#include "democue/metrics.h"
#include "democue/morphs.h"
#include "democue/ocr.h"
#include "democue/picture.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/state_store.h"

namespace democue {

// The model boundary (CONTRIBUTING.md 5): real models in democued, fakes in tests. A missing
// engine leaves out its path.
struct Engines {
  std::unique_ptr<OcrEngine> ocr;           // the video path: T1, T2, T3
  std::unique_ptr<PictureEncoder> picture;  // set exactly when ocr is: T3 scores its keyframes
  std::optional<Transcribe> transcribe;     // the audio path: T4, T5
  std::optional<TagMorphs> tag_morphs;      // finals' Word::morphs; left out, finals carry none
};

// One file session (design.md 5.10).
struct EngineConfig {
  std::filesystem::path video;
  // A separate narration file to hear instead of the video's audio track (design.md 5.2, D-28 A),
  // and the session time of its first sample.
  std::optional<std::filesystem::path> audio;
  std::int64_t audio_offset_ms = 0;
  std::optional<double> speed;  // playback rate; nullopt is speed=max, which never drops (9.7)
  std::filesystem::path log_dir;
  std::vector<NarrationIntent> intents;  // comparison 1 on T5, may be empty
};

// Why an Engine could not be built; the daemon answers SOURCE_UNAVAILABLE or MODEL_LOAD_FAILED.
class EngineError : public std::runtime_error {
 public:
  enum class Kind : std::uint8_t { kSourceUnavailable, kModelLoadFailed };

  EngineError(Kind kind, const std::string& message);

  // Which of the two failed.
  [[nodiscard]] Kind kind() const;

 private:
  Kind kind_;
};

// The pipeline for one input (design.md 4.1, 5.10): sources, queues, the worker threads, the
// session log and the StateStore. A worker that throws closes the store with its error instead of
// ending the process.
class Engine {
 public:
  // Opens the inputs and the session log; at least one engine must be given. Throws EngineError
  // if an input cannot be decoded or the OCR warm-up fails, std::runtime_error if the log
  // directory cannot be written.
  Engine(const EngineConfig& config, Engines engines);
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;
  Engine(Engine&&) = delete;
  Engine& operator=(Engine&&) = delete;
  // Stops the inputs and joins every thread; writes no summary.
  ~Engine();

  // Starts every thread. Session time 0 is `clock`'s zero, so the caller starts it just before.
  void start(SessionClock& clock);

  // The recent session state and its change signal.
  [[nodiscard]] const StateStore& store() const;

  // The session log, for what comes from outside the pipeline: the agent's intents.
  [[nodiscard]] SessionLog& log();

  // Returns once every input has been read and processed.
  void wait_input_end();

  // Stops the inputs and gives T2, T3 and T5 up to `drain` to finish what is queued. Drained:
  // writes the last metrics line and summary.json and returns that summary. Otherwise returns the
  // counts so far with report_ready false, and a later stop finishes. Once drained, rethrows the
  // first worker error instead, without writing summary.json. Calls from several threads run one
  // after another, so a later call returns the same summary or rethrows the same error.
  SessionSummary stop(std::chrono::milliseconds drain);

 private:
  struct Video;
  struct Audio;

  void stop_inputs();
  template <class Body>
  void guard(Body body);
  void worker_done();
  void run_metrics(const std::stop_token& stop);
  void write_metrics(SessionTime now);
  SessionSummary finish();

  SessionClock* clock_ = nullptr;
  std::optional<double> speed_;  // EngineConfig::speed, for summary.json
  PipelineMetrics metrics_;
  SessionLog log_;
  StateStore store_;
  std::unique_ptr<Video> video_;
  std::unique_ptr<Audio> audio_;
  // Guards running_ and error_.
  std::mutex mutex_;
  std::condition_variable workers_done_;
  int running_ = 0;           // T2, T3 and T5 threads not finished
  std::exception_ptr error_;  // the first worker exception
  // Guards summary_ and runs one stop at a time: the daemon's stop request and its exit both stop.
  std::mutex stop_mutex_;
  std::optional<SessionSummary> summary_;  // set once drained
  // Declared last, so they are joined before what they use is destroyed.
  std::jthread journal_;
  std::jthread metrics_thread_;
  std::jthread vision_;
  std::jthread ocr_;
  std::jthread asr_;
};

}  // namespace democue
