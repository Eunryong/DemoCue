#include "dev_run.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "democue/asr.h"
#include "democue/compare/session_dir.h"
#include "democue/engine.h"
#include "democue/ocr.h"
#include "democue/picture.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/sources.h"

namespace democue::dev {

void run_dev_run(const DevRunArgs& args) {
  // Loaded before the session clock starts: loading takes seconds.
  std::optional<WhisperModel> model;
  if (args.model) {
    model.emplace(*args.model, "ko");  // the synthetic sets dev run measures are Korean
  }
  // A run that fails before it has written its own logs and summary must not leave an earlier
  // run's to be read as its result.
  compare::remove_run_outputs(args.log_dir);
  Engines engines;
  if (args.models && (!model || has_video(args.input))) {
    engines.ocr = std::make_unique<OnnxRuntimeOcrEngine>(args.models->ocr);
    engines.picture = std::make_unique<OnnxRuntimePictureEncoder>(args.models->picture);
  }
  if (model) {
    engines.transcribe = [&model](std::span<const float> pcm, std::int64_t origin_ms) {
      return model->transcribe(pcm, origin_ms);
    };
  }
  Engine engine(
      {
          .video = args.input,
          .audio = args.audio,
          .audio_offset_ms = args.audio_offset_ms,
          .speed = args.speed,
          .log_dir = args.log_dir,
          .intents = args.intents,
      },
      std::move(engines));
  SteadySessionClock clock;
  engine.start(clock);
  engine.wait_input_end();
  const SessionSummary::Counts c = engine.stop(std::chrono::milliseconds{0}).counts;
  std::cout << "frames_processed\t" << c.frames_processed << "\nframes_dropped\t"
            << c.frames_dropped << "\nocr_dropped\t"
            << c.ocr_dropped_queue_full + c.ocr_dropped_superseded << "\naudio_dropped_samples\t"
            << c.audio_dropped_samples << "\nasr_partial_skipped\t" << c.asr_partial_skipped
            << "\nasr_audio_skipped_ms\t" << c.asr_audio_skipped_ms << "\nlog_dir\t"
            << args.log_dir.string() << '\n';
}

}  // namespace democue::dev
