#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

#include "democue/ocr.h"
#include "democue/speech.h"

namespace democue::dev {

// The video path's models: OCR and the picture model scoring the same keyframes.
struct VideoModels {
  OcrModelPaths ocr;
  std::filesystem::path picture;
};

struct DevRunArgs {
  std::filesystem::path input;
  // A separate narration file to hear instead of the input's audio track (design.md 5.2, D-28 A),
  // and the session time of its first sample.
  std::optional<std::filesystem::path> audio;
  std::int64_t audio_offset_ms = 0;
  std::optional<double> speed;  // playback rate; nullopt plays as fast as decoding allows
  std::filesystem::path log_dir;
  std::optional<VideoModels> models;  // the video path; without them only the audio path runs
  std::optional<std::filesystem::path> model;  // ggml whisper model; enables the audio path
  std::vector<NarrationIntent> intents;        // the script for comparison 1, may be empty
};

// Plays a media file through T1, T2 and the T3 OCR worker and, with a model, its audio through T4
// and T5 (stages 2 to 4); the video path is skipped without OCR models or, with a model, for
// audio-only input. Writes the session log
// to args.log_dir. Throws on unreadable input, unloadable models, unwritable logs, or an OCR
// failure.
void run_dev_run(const DevRunArgs& args);

}  // namespace democue::dev
