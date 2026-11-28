#pragma once

#include <filesystem>
#include <optional>

#include "democue/ocr.h"

namespace democue::dev {

struct DevRunArgs {
  std::filesystem::path input;
  std::optional<double> speed;  // playback rate; nullopt plays as fast as decoding allows
  std::filesystem::path log_dir;
  OcrModelPaths models;
};

// Plays a video file through T1, T2 and the T3 OCR worker (stage 3 pipeline) and writes the
// session log to args.log_dir. Throws on unreadable input or models, unwritable logs, or an OCR
// failure.
void run_dev_run(const DevRunArgs& args);

}  // namespace democue::dev
