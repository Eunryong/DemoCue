#pragma once

#include <filesystem>
#include <optional>
#include <vector>

#include "democue/ocr.h"
#include "democue/speech.h"

namespace democue::dev {

struct DevRunArgs {
  std::filesystem::path input;
  std::optional<double> speed;  // playback rate; nullopt plays as fast as decoding allows
  std::filesystem::path log_dir;
  OcrModelPaths models;
  std::optional<std::filesystem::path> model;  // ggml whisper model; enables the audio path
  std::vector<NarrationIntent> intents;        // the script for comparison 1, may be empty
};

// Plays a media file through T1, T2 and the T3 OCR worker and, with a model, its audio through T4
// and T5 (stages 2 to 4); the video path is skipped for audio-only input. Writes the session log
// to args.log_dir. Throws on unreadable input, unloadable models, unwritable logs, or an OCR
// failure.
void run_dev_run(const DevRunArgs& args);

}  // namespace democue::dev
