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
  std::filesystem::path registry;  // sessions.jsonl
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

// One line of sessions.jsonl: a session the daemon started, so `report --session` finds its log
// directory after the daemon has exited.
struct SessionRecord {
  std::string session_id;
  std::filesystem::path log_dir;
  std::int64_t pid;
  WallTime started;
};

// Appends {"event":"start",...} in a single write, so lines of concurrent writers never mix.
std::optional<Error> append_session(const RuntimeDir& runtime, const SessionRecord& record);

// The last started session, or the last one named `session_id`; nullopt when there is none.
std::variant<std::optional<SessionRecord>, Error> find_session(
    const RuntimeDir& runtime, const std::optional<std::string>& session_id);

}  // namespace democue::proto
