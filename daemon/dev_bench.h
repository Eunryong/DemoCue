#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "democue/speech.h"

namespace democue::dev {

// One sentence of eval/synthetic/<set>/timeline.json.
struct TimelineEntry {
  NarrationIntent intent;  // intent_id is the line index; text is `narration`
  std::string expected;    // comparison 1 differences (eval/synthetic/README.md); empty if absent
};

// Reads a timeline.json: start and end in seconds and the narration of each sentence. Throws on
// an unreadable or malformed file.
std::vector<TimelineEntry> read_timeline(const std::filesystem::path& file);

struct DevBenchArgs {
  std::filesystem::path log_dir;                // written by `democued dev run`
  std::optional<std::filesystem::path> labels;  // eval/ground_truth/scenes/<video>.json
  std::optional<std::filesystem::path> script;  // timeline.json the run was given
  std::optional<std::filesystem::path> audio;   // the run's input, for word timestamp anchors
};

// Prints the p50/p95/max summary of a session log (design.md 9.5), including the OCR latency of
// stable scenes from the scene start and from stable (P2) split into its parts; with labels,
// scene-change precision and recall; with a script, strict WER and comparison 1 diff precision and
// recall; with the audio too, word timestamp error. Throws on missing or malformed files.
void run_dev_bench(const DevBenchArgs& args);

}  // namespace democue::dev
