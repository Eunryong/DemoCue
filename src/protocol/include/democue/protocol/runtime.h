#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "democue/protocol/errors.h"
#include "democue/protocol/time.h"

namespace democue::proto {

// What the CLI and the daemon of one user share (design.md 9.6: owner-only).
struct RuntimeDir {
  std::filesystem::path dir;
  std::filesystem::path socket;
  std::filesystem::path lock;
  // The daemon's sessions, so a query that finds no daemon tells a crashed session from a finished
  // one. Gone with the runtime directory on reboot, as the daemon is; report reads the log root's.
  std::filesystem::path registry;
  std::filesystem::path daemon_log;
};

// $XDG_RUNTIME_DIR/democue if set, else $TMPDIR/democue; created 0700 and verified owner-only.
// ENGINE_ERROR when it is not, or when the socket path does not fit a sockaddr_un.
std::variant<RuntimeDir, Error> runtime_dir();

// The executable `name` in the running executable's directory: democue and democued are built
// into one directory (CMAKE_RUNTIME_OUTPUT_DIRECTORY), so each finds the other there.
std::filesystem::path sibling_executable(std::string_view name);

// The pid the running daemon wrote into the lock file; nullopt when there is none.
std::optional<std::int64_t> lock_pid(const RuntimeDir& runtime);

// The session list in a log root (`start --out`, `analyze --out`), beside the session directories,
// so `report --session` finds a session's logs after the daemon has exited or the machine
// restarted.
inline constexpr std::string_view kSessionsFile = "sessions.jsonl";

// One line of a session list: a session the daemon started or an analysis.
struct SessionRecord {
  std::string session_id;
  std::filesystem::path log_dir;
  std::int64_t pid;
  WallTime started;
};

// Appends {"event":"start",...} to the session list `file` in a single write, so lines of
// concurrent writers never mix.
std::optional<Error> append_session(const std::filesystem::path& file, const SessionRecord& record);

// The last started session in the session list `file`, or the last one named `session_id`;
// nullopt when there is none or no file.
std::variant<std::optional<SessionRecord>, Error> find_session(
    const std::filesystem::path& file, const std::optional<std::string>& session_id);

}  // namespace democue::proto
