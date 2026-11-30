#include "analyze.h"

#include <unistd.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/videoio.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/wire.h"
#include "democue/engine.h"
#include "democue/protocol/commands.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/protocol/time.h"
#include "democue/session_clock.h"
#include "session.h"

namespace democue::daemon {

namespace {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;
using proto::ErrorCode;

constexpr double kMsPerSecond = 1000;

const proto::CommandSpec& analyze_spec() {
  return proto::kCommands.at(static_cast<std::size_t>(proto::Command::kAnalyze));
}

proto::Error argument_error(std::string_view flag, const std::string& message, json details) {
  details.emplace("flag", flag);
  details.emplace("usage", proto::usage(analyze_spec()));
  return {
      .code = ErrorCode::kInvalidArgument,
      .message = std::string(flag) + ": " + message,
      .details = std::move(details),
  };
}

// The length the container states, as the engine opens it; nullopt when it cannot be decoded.
std::optional<std::int64_t> video_ms(const fs::path& video) {
  const cv::VideoCapture capture(video.string(), cv::CAP_FFMPEG);
  if (!capture.isOpened()) {
    return std::nullopt;
  }
  const double fps = capture.get(cv::CAP_PROP_FPS);
  const double frames = capture.get(cv::CAP_PROP_FRAME_COUNT);
  return fps > 0 ? std::llround(frames * kMsPerSecond / fps) : 0;
}

}  // namespace

std::optional<proto::Error> check_analysis_inputs(const proto::AnalyzeArgs& args) {
  const std::array<std::pair<std::string_view, std::optional<fs::path>>, 3> files{{
      {"--video", args.video},
      {"--tts-audio", args.tts_audio},
      {"--script-file", args.script_file},
  }};  // NOLINT(readability-trailing-comma): the outer braces are std::array's own aggregate
  for (const auto& [flag, file] : files) {
    if (file && !fs::is_regular_file(*file)) {
      return argument_error(flag, "no such file", {{"path", *file}});
    }
  }
  if (args.script_file) {
    try {
      static_cast<void>(compare::read_script(*args.script_file));
    } catch (const std::runtime_error& e) {
      return argument_error("--script-file", e.what(), {{"path", *args.script_file}});
    }
  }
  if (!args.tts_audio) {
    return std::nullopt;
  }
  const auto duration = video_ms(args.video);
  if (!duration) {
    return proto::Error{
        .code = ErrorCode::kSourceUnavailable,
        .message = "cannot decode video " + args.video.string(),
        .details = {{"video", args.video}},
    };
  }
  // Provisional reading of design.md 8.9 "offset outside the video": the narration's first sample
  // lies more than the video's length before or after its start, where little or none of it can
  // overlap the video.
  if (args.tts_offset_ms >= *duration || -args.tts_offset_ms >= *duration) {
    return argument_error("--tts-offset-ms",
                          "outside the video's " + std::to_string(*duration) + " ms",
                          {{"duration_ms", *duration}});
  }
  return std::nullopt;
}

std::optional<proto::Error> run_analysis(const proto::AnalyzeArgs& args, const fs::path& log_dir,
                                         const Models& models) {
  // Started once the engine is built, so session time 0 is the first frame, not model loading;
  // declared first, so it outlives the engine that reads it.
  std::optional<SteadySessionClock> clock;
  try {
    // The engine truncates the logs of an earlier run in `log_dir`; its inputs must go with them.
    compare::remove_analyze_inputs(log_dir);
    auto opened = open_engine(
        {
            .video = args.video,
            .audio = args.tts_audio,
            .audio_offset_ms = args.tts_offset_ms,
            .speed = std::nullopt,
            .log_dir = log_dir,
            .intents = {},  // offline comparison 1 runs on the whole script in compare, not on T5
        },
        models);
    if (auto* failed = std::get_if<proto::Error>(&opened)) {
      return std::move(*failed);
    }
    Engine& engine = *std::get<std::unique_ptr<Engine>>(opened);
    engine.start(clock.emplace());
    engine.wait_input_end();
    // Every input is processed, so no drain time is needed; rethrows a worker's error.
    static_cast<void>(engine.stop(std::chrono::milliseconds{0}));
    compare::write_analyze_inputs(log_dir,
                                  {
                                      .video = args.video.string(),
                                      .tts_audio = args.tts_audio.has_value(),
                                      .tts_offset_ms = args.tts_offset_ms,
                                  },
                                  args.script_file);
  } catch (const std::exception& e) {
    return proto::Error{
        .code = ErrorCode::kEngineError,
        .message = e.what(),
        .details = {{"log_dir", log_dir}},
    };
  }
  return std::nullopt;
}

proto::Reply report_of(const fs::path& log_dir, const compare::Thresholds& thresholds,
                       const proto::ReportArgs& args) {
  compare::SessionDir session;
  try {
    session = compare::read_session_dir(log_dir);
  } catch (const std::runtime_error& e) {
    return proto::Error{
        .code = ErrorCode::kEngineError,
        .message = e.what(),
        .details = {{"path", log_dir}},
    };
  }
  const compare::Report report = compare::analyze_session(session, thresholds);
  return compare::report_reply(session, report, thresholds, args);
}

std::pair<proto::Meta, proto::Reply> analyze(const proto::AnalyzeArgs& args, const Models& models,
                                             const proto::RuntimeDir& runtime) {
  proto::Meta meta{
      .command = analyze_spec().name,
      .session_id = std::nullopt,
      .now_ms = std::nullopt,
  };
  if (auto bad = check_analysis_inputs(args)) {
    return {meta, *std::move(bad)};
  }
  const auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
  auto made = create_log_dir(args.out, now, "a");
  if (auto* error = std::get_if<proto::Error>(&made)) {
    return {meta, std::move(*error)};
  }
  const fs::path& log_dir = std::get<fs::path>(made);
  if (auto failed = run_analysis(args, log_dir, models)) {
    return {meta, *std::move(failed)};
  }
  const proto::SessionRecord record{
      .session_id = log_dir.filename().string(),
      .log_dir = log_dir,
      .pid = ::getpid(),
      .started = now,
  };
  if (auto failed = proto::append_session(runtime, record)) {
    return {meta, *std::move(failed)};
  }
  meta.session_id = record.session_id;
  proto::Reply reply =
      report_of(log_dir, compare::kThresholds, {.query = args.query, .cursor = {}});
  if (const auto* data = std::get_if<json>(&reply)) {
    meta.now_ms = data->at("input").at("duration_ms").get<std::int64_t>();  // media time at the end
  }
  return {meta, std::move(reply)};
}

std::string serve_analyze_line(std::string_view line, const Models& models,
                               const proto::RuntimeDir& runtime) {
  const auto dump = [](const proto::Meta& meta, const proto::Reply& reply) {
    return proto::envelope(meta, reply).dump(-1, ' ', false, json::error_handler_t::replace);
  };
  const auto raw = proto::read_request_line(line);
  if (const auto* error = std::get_if<proto::Error>(&raw)) {
    return dump({}, *error);
  }
  const auto& request = std::get<proto::RawRequest>(raw);
  const proto::Meta meta{
      .command = proto::kCommands.at(static_cast<std::size_t>(request.command)).name,
      .session_id = std::nullopt,
      .now_ms = std::nullopt,
  };
  if (request.command != proto::Command::kAnalyze) {
    return dump(meta, proto::Error{
                          .code = ErrorCode::kInvalidArgument,
                          .message = "this democued runs one analyze; " +
                                     std::string(meta.command.value_or("")) +
                                     " goes to the session daemon's socket",
                      });
  }
  const auto parsed = proto::parse_request(request);
  if (const auto* error = std::get_if<proto::Error>(&parsed)) {
    return dump(meta, *error);
  }
  const auto [analyzed, reply] =
      analyze(std::get<proto::AnalyzeArgs>(std::get<proto::Request>(parsed).args), models, runtime);
  return dump(analyzed, reply);
}

}  // namespace democue::daemon
