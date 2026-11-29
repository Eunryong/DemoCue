#pragma once

#include <filesystem>
#include <optional>

namespace democue::dev {

struct DevRunArgs {
  std::filesystem::path input;
  std::optional<double> speed;  // playback rate; nullopt plays as fast as decoding allows
  std::filesystem::path log_dir;
};

// Plays a video file through T1 and T2 (stage 2 pipeline) and writes the session log to
// args.log_dir. Throws on unreadable input or unwritable logs.
void run_dev_run(const DevRunArgs& args);

}  // namespace democue::dev
