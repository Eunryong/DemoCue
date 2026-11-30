#pragma once

#include <filesystem>

namespace democue::dev {

// Prints the design.md 10.2 metrics of the runs listed in `runs`, one
// `<labels.json>\t<report.json>` per line (blank and # lines skipped): per run, then by set, E1
// shift, split and pooled. Throws on a missing or malformed file.
void run_dev_eval(const std::filesystem::path& runs);

}  // namespace democue::dev
