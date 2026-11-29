#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>

#include "democue/compare/report.h"
#include "democue/ocr.h"

namespace democue::dev {

struct DevAnalyzeArgs {
  std::filesystem::path video;
  std::optional<std::filesystem::path> tts_audio;  // separate narration file (D-28 A)
  std::int64_t tts_offset_ms = 0;                  // video time of its first sample
  std::optional<std::filesystem::path> script;     // one sentence per line (D-27 A)
  std::filesystem::path out;                       // session log directory, report.json inside
  OcrModelPaths ocr;
  std::filesystem::path whisper;
  bool include_ok = false;
};

// Offline analysis (design.md 8.9, 9.7, D-29 A): plays the video through the whole pipeline at
// speed=max, where nothing is dropped, saves the inputs next to the logs, then writes the report
// as write_report does. Throws on unreadable input, unloadable models or unwritable logs.
void run_dev_analyze(const DevAnalyzeArgs& args);

// Builds report.json in a finished session log directory from the logs alone, so thresholds can be
// tried again without OCR or ASR. Prints the report's path.
void write_report(const std::filesystem::path& dir, const compare::Thresholds& thresholds,
                  bool include_ok);

}  // namespace democue::dev
