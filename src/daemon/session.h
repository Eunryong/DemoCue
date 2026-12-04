#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <variant>

#include "check.h"
#include "democue/engine.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/protocol/time.h"
#include "democue/session_clock.h"
#include "live.h"
#include "models.h"

namespace democue::daemon {

// A started session (design.md 5.10): the engine, the clock it runs on and the wall-time mapping.
// NOLINTBEGIN(misc-non-private-member-variables-in-classes): a record; the constructor only
// starts the clock and reads the wall time with it
struct Session {
  Session(std::string id, std::filesystem::path log_dir, double speed,
          std::unique_ptr<Engine> engine);

  [[nodiscard]] std::int64_t now_ms() const;  // media time: the clock's time times the speed
  [[nodiscard]] Live live() const;

  std::string id;
  std::filesystem::path log_dir;
  SteadySessionClock clock;  // session time 0 is construction
  proto::WallClock wall;     // its start is the wall time at construction
  std::unique_ptr<Engine> engine;
  IntentBook intents;  // journals through the engine's log
};
// NOLINTEND(misc-non-private-member-variables-in-classes)

// <out>/<prefix>-YYYYMMDD-HHMMSS at `now` in UTC, or that name with -2, -3, ... when it is taken.
// The prefix is "s" for a session (design.md 8.2) and "a" for an analysis (8.9).
std::variant<std::filesystem::path, proto::Error> create_log_dir(const std::filesystem::path& out,
                                                                 proto::WallTime now,
                                                                 std::string_view prefix);

struct Models {
  ModelFiles files;
  LoadEngines load;
};

// `models` with the files of `dir` when a request names a model directory.
Models with_model_dir(const Models& models, const std::optional<std::filesystem::path>& dir);

// The engine over `config` with the models loaded, whisper hearing `language`: MODEL_LOAD_FAILED,
// SOURCE_UNAVAILABLE or ENGINE_ERROR when either fails.
std::variant<std::unique_ptr<Engine>, proto::Error> open_engine(const EngineConfig& config,
                                                                const Models& models,
                                                                proto::Lang language);

struct Started {
  std::unique_ptr<Session> session;
  nlohmann::ordered_json data;  // schemas/start.json
};

// design.md 8.2 into `log_dir`: loads the models (of --model-dir, else `defaults`), builds and
// starts the engine, writes session.json and the registry line, and returns once the first frame is
// processed or `deadline` passes.
std::variant<Started, proto::Error> start_session(const proto::StartArgs& args,
                                                  const std::filesystem::path& log_dir,
                                                  const Models& defaults,
                                                  const proto::RuntimeDir& runtime,
                                                  std::chrono::steady_clock::time_point deadline);

// design.md 8.3: stops the engine, giving the pipeline up to `drain`; data matches
// schemas/stop.json. A worker error is ENGINE_ERROR.
proto::Reply stop_session(Session& session, std::chrono::milliseconds drain);

}  // namespace democue::daemon
