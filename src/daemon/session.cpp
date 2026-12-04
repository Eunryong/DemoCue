#include "session.h"

#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/videoio.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>

#include "democue/audio_ring.h"
#include "democue/engine.h"
#include "democue/metrics.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/protocol/time.h"
#include "democue/session_log.h"
#include "democue/state_store.h"
#include "models.h"

namespace democue::daemon {

namespace {

namespace fs = std::filesystem;
namespace chrono = std::chrono;
using json = nlohmann::ordered_json;
using proto::ErrorCode;
using std::chrono::steady_clock;

proto::Error error(ErrorCode code, std::string message, json details = json::object()) {
  return {.code = code, .message = std::move(message), .details = std::move(details)};
}

// design.md 8.2's id: "s-20261128-112700" for 2026-11-28T11:27:00Z.
std::string session_id(proto::WallTime now, std::string_view prefix) {
  const auto day = chrono::floor<chrono::days>(now);  // NOLINT(misc-include-cleaner): in <chrono>
  const chrono::year_month_day date{day};
  const chrono::hh_mm_ss time{chrono::floor<chrono::seconds>(now) - day};
  return std::format("{}-{:04}{:02}{:02}-{:02}{:02}{:02}", prefix, static_cast<int>(date.year()),
                     static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                     time.hours().count(), time.minutes().count(), time.seconds().count());
}

std::string_view audio_kind(proto::AudioKind kind) {
  return kind == proto::AudioKind::kFile ? "file" : "from_video";
}

std::optional<proto::Error> write_session_json(const proto::StartArgs& args,
                                               const Session& session) {
  const json record{
      {"session_id", session.id},
      {"started_at", {{"t_ms", 0}, {"wall", proto::format_wall(session.wall.start)}}},
      {"speed", args.speed},
      {"video", args.video},
      {"audio_kind", audio_kind(args.audio_kind)},
      {"audio", args.audio ? json(*args.audio) : json()},
      {"audio_offset_ms", args.audio_offset_ms},
  };
  const fs::path file = session.log_dir / "session.json";
  std::ofstream out(file);
  out << record.dump() << '\n';
  if (!out.flush()) {
    return error(ErrorCode::kEngineError, "cannot write session.json", {{"path", file}});
  }
  return std::nullopt;
}

// design.md 8.2: start answers once the engine has processed its first frame, which opens scene 0.
std::optional<proto::Error> wait_first_frame(const StateStore& store,
                                             steady_clock::time_point deadline) {
  for (;;) {
    const auto [version, scene, closed, engine_error] = store.read([](const StoreState& s) {
      return std::tuple(s.version, !s.scenes.empty(), s.closed, s.engine_error);
    });
    if (scene) {
      return std::nullopt;
    }
    if (closed || steady_clock::now() >= deadline) {
      return error(ErrorCode::kEngineError,
                   engine_error.value_or("no frame was processed before the deadline"));
    }
    store.wait_change(version, deadline);
  }
}

json start_data(const proto::StartArgs& args, const Session& session, const ModelFiles& files,
                std::int64_t warmup_ms) {
  const cv::VideoCapture video(args.video.string());  // the engine has opened it already
  return {
      {"session_id", session.id},
      {"started_at", {{"t_ms", 0}, {"wall", proto::format_wall(session.wall.start)}}},
      {
          "video_info",
          {
              {"width", std::lround(video.get(cv::CAP_PROP_FRAME_WIDTH))},
              {"height", std::lround(video.get(cv::CAP_PROP_FRAME_HEIGHT))},
              {"fps", video.get(cv::CAP_PROP_FPS)},
              {"kind", "file"},
          },
      },
      {"audio_info", {{"sample_rate", kSampleRate}, {"kind", audio_kind(args.audio_kind)}}},
      {
          "models",
          {
              {"ocr_det", files.det.filename()},
              {"ocr_rec", files.rec.filename()},
              {"ocr_runtime", "onnxruntime"},
              {"asr", files.whisper.filename()},
          },
      },
      {"warmup_ms", warmup_ms},
      {"log_dir", session.log_dir},
  };
}

json latency(const LatencyStats& s) {
  return {{"p50", s.p50}, {"p95", s.p95}, {"max", s.max}, {"count", s.count}};
}

}  // namespace

Session::Session(std::string id, fs::path log_dir, double speed, std::unique_ptr<Engine> engine)
    : id(std::move(id)),
      log_dir(std::move(log_dir)),
      wall{
          .start = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()),
          .speed = speed,
      },
      engine(std::move(engine)),
      intents(this->engine->log()) {}

std::int64_t Session::now_ms() const { return live().now_ms(); }

Live Session::live() const { return {.store = engine->store(), .clock = clock, .wall = wall}; }

std::variant<fs::path, proto::Error> create_log_dir(const fs::path& out, proto::WallTime now,
                                                    std::string_view prefix) {
  const std::string id = session_id(now, prefix);
  std::error_code ec;
  fs::create_directories(out, ec);
  for (int n = 1; !ec; ++n) {
    fs::path dir = out / (n == 1 ? id : id + '-' + std::to_string(n));
    if (fs::create_directory(dir, ec)) {
      return dir;
    }
  }
  return error(ErrorCode::kEngineError, "cannot create the session log directory: " + ec.message(),
               {{"path", out}});
}

Models with_model_dir(const Models& models, const std::optional<fs::path>& dir) {
  return dir ? Models{.files = model_files(*dir), .load = models.load} : models;
}

std::variant<std::unique_ptr<Engine>, proto::Error> open_engine(const EngineConfig& config,
                                                                const Models& models,
                                                                proto::Lang language) {
  Engines engines;
  try {
    engines = models.load(models.files, language == proto::Lang::kEn ? "en" : "ko");
  } catch (const std::exception& e) {
    return error(ErrorCode::kModelLoadFailed, e.what(), {{"path", models.files.dir}});
  }
  try {
    return std::make_unique<Engine>(config, std::move(engines));
  } catch (const EngineError& e) {
    const bool source = e.kind() == EngineError::Kind::kSourceUnavailable;
    return error(source ? ErrorCode::kSourceUnavailable : ErrorCode::kModelLoadFailed, e.what(),
                 {{"video", config.video}, {"audio", config.audio ? json(*config.audio) : json()}});
  } catch (const std::exception& e) {  // the session log could not be written
    return error(ErrorCode::kEngineError, e.what(), {{"log_dir", config.log_dir}});
  }
}

std::variant<Started, proto::Error> start_session(const proto::StartArgs& args,
                                                  const fs::path& log_dir, const Models& defaults,
                                                  const proto::RuntimeDir& runtime,
                                                  steady_clock::time_point deadline) {
  const Models models = with_model_dir(defaults, args.model_dir);
  std::error_code ec;
  if (args.script_file && !fs::copy_file(*args.script_file, log_dir / "script.txt", ec)) {
    return error(ErrorCode::kInvalidArgument, "--script-file: cannot copy: " + ec.message(),
                 {{"flag", "--script-file"}, {"path", *args.script_file}});
  }
  const auto loading = steady_clock::now();
  auto built = open_engine(
      {
          .video = args.video,
          .audio = args.audio,
          .audio_offset_ms = args.audio_offset_ms,
          .speed = args.speed,
          .log_dir = log_dir,
          .intents = {},  // the script is not given to T5 (D-6 A); report reads script.txt
      },
      models, args.lang);
  if (auto* failed = std::get_if<proto::Error>(&built)) {
    return std::move(*failed);
  }
  const auto warmup =
      std::chrono::duration_cast<std::chrono::milliseconds>(steady_clock::now() - loading);
  auto session = std::make_unique<Session>(log_dir.filename().string(), log_dir, args.speed,
                                           std::get<std::unique_ptr<Engine>>(std::move(built)));
  if (auto failed = write_session_json(args, *session)) {
    return *std::move(failed);
  }
  const proto::SessionRecord record{
      .session_id = session->id,
      .log_dir = log_dir,
      .pid = ::getpid(),
      .started = session->wall.start,
  };
  if (auto failed = proto::append_session(runtime.registry, record)) {
    return *std::move(failed);
  }
  if (auto failed = proto::append_session(args.out / proto::kSessionsFile, record)) {
    return *std::move(failed);
  }
  session->engine->start(session->clock);
  if (auto failed = wait_first_frame(session->engine->store(), deadline)) {
    return *std::move(failed);
  }
  json data = start_data(args, *session, models.files, warmup.count());
  return Started{.session = std::move(session), .data = std::move(data)};
}

proto::Reply stop_session(Session& session, std::chrono::milliseconds drain) {
  SessionSummary summary;
  try {
    summary = session.engine->stop(drain);
  } catch (const std::exception& e) {
    return error(ErrorCode::kEngineError, e.what(), {{"log_dir", session.log_dir}});
  }
  const StoreTotals totals =
      session.engine->store().read([](const StoreState& s) { return s.totals; });
  const SessionSummary::Counts& c = summary.counts;
  return json{
      {"session_id", session.id},
      {"duration_ms", summary.duration_ms},
      {
          "counts",
          {
              {"frames_in", c.frames_in},
              {"frames_processed", c.frames_processed},
              {"frames_dropped", c.frames_dropped},
              {"scenes", totals.scenes},
              {"ocr_done", totals.ocr_ready},
              {"ocr_dropped", c.ocr_dropped_queue_full + c.ocr_dropped_superseded},
              {"utterances", c.utterances_final},
              {"checks", session.intents.checks()},
          },
      },
      {
          "latency_ms",
          {
              {"vision", latency(summary.latency_ms.vision)},
              {"decode_late", latency(summary.latency_ms.decode_late)},
              {"audio_late", latency(summary.latency_ms.audio_late)},
          },
      },
      {"report_ready", summary.report_ready},
      {"log_dir", session.log_dir},
  };
}

}  // namespace democue::daemon
