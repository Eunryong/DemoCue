#pragma once

#include <filesystem>
#include <optional>

namespace democue::dev {

struct DevBenchArgs {
  std::filesystem::path log_dir;                // written by `democued dev run`
  std::optional<std::filesystem::path> labels;  // eval/ground_truth/scenes/<video>.json
};

// Prints the p50/p95/max summary of a session log (design.md 9.5), including the OCR latency of
// stable scenes from the scene start and from stable (P2) split into its parts, and, with labels,
// scene-change precision and recall. Throws on missing or malformed log files.
void run_dev_bench(const DevBenchArgs& args);

}  // namespace democue::dev
