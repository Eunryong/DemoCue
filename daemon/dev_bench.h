#pragma once

#include <filesystem>
#include <optional>

namespace democue::dev {

struct DevBenchArgs {
  std::filesystem::path log_dir;                // written by `democued dev run`
  std::optional<std::filesystem::path> labels;  // eval/ground_truth/scenes/<video>.json
};

// Prints the p50/p95/max summary of a session log (design.md 9.5) and, with labels, scene-change
// precision and recall. Throws on missing or malformed log files.
void run_dev_bench(const DevBenchArgs& args);

}  // namespace democue::dev
