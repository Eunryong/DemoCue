#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace democue::dev {

// One run of a command: what it printed on stdout, its exit code, and the time from posix_spawn
// to waitpid on steady_clock.
struct Timed {
  double external_ms = 0;
  int exit_code = -1;
  std::string out;
};

// Runs argv[0] with stdin on /dev/null and stdout on a pipe. Throws if it cannot be spawned.
Timed run_timed(const std::vector<std::string>& argv);

// A line of p4.jsonl: ok when the command exited 0 with an ok envelope; elapsed_ms is the
// envelope's meta.elapsed_ms, nullopt when it printed none.
struct P4Sample {
  int i = 0;
  double external_ms = 0;
  std::optional<std::int64_t> elapsed_ms;
  bool ok = false;
};

P4Sample p4_sample(int i, const Timed& run);

struct DevP4Args {
  std::filesystem::path video;
  std::string audio_kind;
  std::optional<std::filesystem::path> audio;
  int minutes = 0;
  std::filesystem::path out;                     // p4.jsonl and the session log
  std::optional<std::filesystem::path> democue;  // default: the democue beside democued
};

// P4 (design.md 9.4): `democue start`, then `democue observe` once a second for `minutes`, then
// `democue stop`. Writes p4.jsonl and prints p50/p95/max of the external and the reported time,
// the failures and the hardware. Throws if start fails.
void run_dev_p4(const DevP4Args& args);

}  // namespace democue::dev
