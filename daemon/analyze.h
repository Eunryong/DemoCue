#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "democue/compare/report.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "session.h"

namespace democue::daemon {

// design.md 8.9 inputs that exist and fit together: INVALID_ARGUMENT naming the flag, or
// SOURCE_UNAVAILABLE when the video has to be opened for its duration and cannot be.
std::optional<proto::Error> check_analysis_inputs(const proto::AnalyzeArgs& args);

// The offline analysis of checked `args` into `log_dir` (design.md 9.7, D-29 A): loads the models,
// plays the video through the engine at speed=max, where nothing is dropped, then writes
// analyze.json and script.txt beside the logs. `dev analyze` and `democue analyze` both run it.
std::optional<proto::Error> run_analysis(const proto::AnalyzeArgs& args,
                                         const std::filesystem::path& log_dir,
                                         const Models& models);

// design.md 8.8 data of the session log directory `log_dir` through `args`: ENGINE_ERROR when the
// logs cannot be read.
proto::Reply report_of(const std::filesystem::path& log_dir, const compare::Thresholds& thresholds,
                       const proto::ReportArgs& args);

// `democue analyze`: run_analysis into a new <out>/a-YYYYMMDD-HHMMSS, a registry line so that
// `democue report --session` finds it, and its report through the request's filters.
std::pair<proto::Meta, proto::Reply> analyze(const proto::AnalyzeArgs& args, const Models& models,
                                             const proto::RuntimeDir& runtime);

// One request line for the one-shot daemon (serve --conn-fd): the envelope line of analyze, or
// INVALID_ARGUMENT for any other command, which belongs on the session daemon's socket.
std::string serve_analyze_line(std::string_view line, const Models& models,
                               const proto::RuntimeDir& runtime);

}  // namespace democue::daemon
