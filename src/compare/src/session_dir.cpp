#include "democue/compare/session_dir.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/protocol/time.h"
#include "democue/shared/log_names.h"
#include "democue/shared/report_names.h"
#include "democue/shared/wire_name.h"
#include "democue/speech.h"
#include "thresholds_json.h"  // IWYU pragma: keep (Thresholds to_json and from_json)

namespace democue::compare {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AnalyzeInput, video, tts_audio, tts_offset_ms)

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

// summary.json counters of work the pipeline dropped (design.md 9.3); offline they must all be 0.
constexpr std::array<std::string_view, 6> kDropCounters{
    "frames_dropped", "ocr_dropped_queue_full", "ocr_dropped_superseded",
    "log_dropped",    "audio_dropped_samples",  "asr_audio_skipped_ms",
};

std::ifstream open_for_reading(const fs::path& file) {
  std::ifstream in(file);
  if (!in) {
    throw std::runtime_error("cannot read " + file.string());
  }
  return in;
}

// Runs `read` and prefixes any error it throws with `where`, the file or file:line it was reading.
template <class Read>
auto located(const std::string& where, Read read) {
  try {
    return read();
  } catch (const std::exception& e) {
    throw std::runtime_error(where + ": " + e.what());
  }
}

json read_json(const fs::path& file) {
  std::ifstream in = open_for_reading(file);
  return located(file.string(), [&] { return json::parse(in); });
}

// A live log's writer may be mid-line, so a last line without its newline is left out.
template <class OnLine>
void for_each_json_line(const fs::path& file, OnLine on_line) {
  std::ifstream in = open_for_reading(file);
  std::size_t number = 0;
  for (std::string line; std::getline(in, line) && !in.eof();) {
    ++number;
    located(std::format("{}:{}", file.string(), number), [&] { on_line(json::parse(line)); });
  }
}

// A logged quad, [[x, y] x 4].
std::array<std::array<float, 2>, 4> quad(const json& corners) {
  constexpr std::size_t kCorners = 4;
  if (corners.size() != kCorners) {
    throw std::invalid_argument("a box needs 4 corners");
  }
  std::array<std::array<float, 2>, 4> out{};
  for (std::size_t i = 0; i < kCorners; ++i) {
    out.at(i) = {corners.at(i).at(0).get<float>(), corners.at(i).at(1).get<float>()};
  }
  return out;
}

OcrResult ocr_result(const json& line) {
  const json& image = line.at("image");
  OcrResult ocr{
      .image_w = image.at(0).get<int>(),
      .image_h = image.at(1).get<int>(),
      .blocks = {},
      .pictures = {},
  };
  for (const json& block : line.at("blocks")) {
    ocr.blocks.push_back({
        .text = block.at("text").get<std::string>(),
        .confidence = block.at("confidence").get<float>(),
        .box = bounding_box(quad(block.at("box"))),
    });
  }
  for (const json& picture : line.value("pictures", json::array())) {
    const json& box = picture.at("box");
    ocr.pictures.push_back({
        .cls = picture.at("class").get<std::string>(),
        .score = picture.at("score").get<float>(),
        .box =
            {
                .x = box.at(0).get<int>(),
                .y = box.at(1).get<int>(),
                .w = box.at(2).get<int>(),
                .h = box.at(3).get<int>(),
            },
    });
  }
  return ocr;
}

struct SceneLog {
  std::vector<Scene> scenes;  // the last one ends at its own start until the media end is known
  std::int64_t last_t_ms = 0;
  std::uint64_t ocr_skipped = 0;
};

void apply_ocr(const json& line, SceneLog& log) {
  const auto id = line.at("scene_id").get<std::int64_t>();
  auto newest_first = log.scenes | std::views::reverse;
  const auto scene = std::ranges::find(newest_first, id, &Scene::scene_id);
  if (scene == newest_first.end()) {
    ++log.ocr_skipped;  // its scene_start was dropped under real-time backpressure
    return;
  }
  const auto status = line.at("ocr_status").get<std::string>();
  if (status == wire_name(OcrStatus::kReady)) {
    scene->ocr = ocr_result(line);
  } else if (status == wire_name(OcrStatus::kDropped)) {
    scene->ocr = NoOcr::kDropped;
  } else {
    throw std::invalid_argument("unknown ocr_status " + status);
  }
}

void apply_motion(const json& line, SceneLog& log) {
  const auto id = line.at("scene_id").get<std::int64_t>();
  auto newest_first = log.scenes | std::views::reverse;
  const auto scene = std::ranges::find(newest_first, id, &Scene::scene_id);
  if (scene == newest_first.end()) {
    return;
  }
  const json& box = line.at("box");
  scene->motions.push_back({
      .t_start_ms = line.at("t_start_ms").get<std::int64_t>(),
      .t_end_ms = line.at("t_end_ms").get<std::int64_t>(),
      .peak_ratio = line.at("peak_ratio").get<float>(),
      .box =
          {
              .x = box.at(0).get<int>(),
              .y = box.at(1).get<int>(),
              .w = box.at(2).get<int>(),
              .h = box.at(3).get<int>(),
          },
  });
}

// scene_start opens a scene that ends at the next start; OCR events arrive later from T3 and name
// their scene.
SceneLog read_scenes(const fs::path& file) {
  SceneLog log;
  for_each_json_line(file, [&](const json& line) {
    log.last_t_ms = std::max(log.last_t_ms, line.value("t_ms", std::int64_t{0}));
    const auto event = line.at("event").get<std::string>();
    if (event == wire_name(LogEvent::kSceneStart)) {
      const auto t_ms = line.at("t_ms").get<std::int64_t>();
      if (!log.scenes.empty()) {
        log.scenes.back().t_end_ms = t_ms;
      }
      log.scenes.push_back({
          .scene_id = line.at("scene_id").get<std::int64_t>(),
          .t_start_ms = t_ms,
          .t_end_ms = t_ms,
          .ocr = NoOcr::kUnstable,
          .motions = {},
      });
    } else if (event == wire_name(LogEvent::kSceneOcr)) {
      apply_ocr(line, log);
    } else if (event == wire_name(LogEvent::kSceneMotion)) {
      apply_motion(line, log);
    } else if (event != wire_name(LogEvent::kSceneStable)) {
      throw std::invalid_argument("unknown event " + event);
    }
  });
  return log;
}

struct UtteranceLog {
  std::vector<Utterance> finals;
  std::int64_t last_t_ms = 0;  // partials included
};

// Logs written before Kiwi tagging (D-7) have none, so their words give no terms.
std::vector<Morph> morphs_of(const json& word) {
  std::vector<Morph> morphs;
  for (const json& m : word.value("morphs", json::array())) {
    Morph morph{
        .form = m.at(0).get<std::string>(),
        .tag = m.at(1).get<std::string>(),
        .begin = m.at(2).get<std::int32_t>(),
        .end = m.at(3).get<std::int32_t>(),
    };
    if (morph.begin < 0 || morph.end < morph.begin) {
      throw std::invalid_argument("morpheme " + m.dump() + " has no span in its word");
    }
    morphs.push_back(std::move(morph));
  }
  return morphs;
}

Utterance final_utterance(const json& line) {
  Utterance u{
      .utterance_id = line.at("utterance_id").get<std::int64_t>(),
      .t_start_ms = line.at("t_start_ms").get<std::int64_t>(),
      .t_end_ms = line.at("t_end_ms").get<std::int64_t>(),
      .text = line.at("text").get<std::string>(),
      .words = {},
      .avg_prob = line.at("avg_prob").get<float>(),
      .degraded = line.at("degraded").get<bool>(),
      .final = FinalInfo{},
  };
  for (const json& w : line.at("words")) {
    u.words.push_back({
        .text = w.at("text").get<std::string>(),
        .t_start_ms = w.at("t_start_ms").get<std::int64_t>(),
        .t_end_ms = w.at("t_end_ms").get<std::int64_t>(),
        .prob = w.at("prob").get<float>(),
        .morphs = morphs_of(w),
    });
  }
  return u;
}

UtteranceLog read_utterances(const fs::path& file) {
  UtteranceLog log;
  for_each_json_line(file, [&](const json& line) {
    log.last_t_ms = std::max(log.last_t_ms, line.at("t_end_ms").get<std::int64_t>());
    if (line.at("status").get<std::string>() == wire_name(UtteranceStatus::kFinal)) {
      log.finals.push_back(final_utterance(line));
    }
  });
  return log;
}

struct SummaryFile {
  SessionSummary summary;
  std::int64_t media_end_ms = 0;
};

SummaryFile read_summary(const fs::path& file) {
  const json summary = read_json(file);
  return located(file.string(), [&] {
    const json& counts = summary.at("counts");
    SummaryFile read{
        .summary =
            {
                .wall_time_ms = summary.at("duration_ms").get<std::int64_t>(),
                .dropped_total = 0,
                .asr_gap_ms = counts.at("asr_audio_skipped_ms").get<std::int64_t>(),
            },
        .media_end_ms = summary.at("media_end_ms").get<std::int64_t>(),
    };
    for (const std::string_view counter : kDropCounters) {
      read.summary.dropped_total += counts.at(counter).get<std::uint64_t>();
    }
    return read;
  });
}

// session.json, written by the daemon when the session starts.
proto::WallClock read_wall_clock(const fs::path& file) {
  const json session = read_json(file);
  return located(file.string(), [&] {
    const auto started = proto::parse_time(session.at("started_at").at("wall").get<std::string>());
    const auto* wall = started ? std::get_if<proto::WallTime>(&*started) : nullptr;
    const auto speed = session.at("speed").get<double>();
    if (wall == nullptr || !(speed > 0)) {
      throw std::invalid_argument("started_at.wall must be a UTC time and speed above 0");
    }
    return proto::WallClock{.start = *wall, .speed = speed};
  });
}

Hint hint(const std::string& name) {
  const std::optional<Hint> parsed = parse_wire<Hint>(name);
  if (!parsed) {
    throw std::invalid_argument("unknown hint " + name);
  }
  return *parsed;
}

// intents.jsonl: a line per registration or update of an intent; the last line per id holds it.
std::vector<TimedIntent> read_intents(const fs::path& file) {
  std::map<std::int64_t, TimedIntent> by_id;
  for_each_json_line(file, [&](const json& line) {
    const json& end = line.at("t_end_ms");
    TimedIntent intent{
        .intent_id = line.at("intent_id").get<std::int64_t>(),
        .text = line.at("text").get<std::string>(),
        .t_start_ms = line.at("t_start_ms").get<std::int64_t>(),
        .t_end_ms = end.is_null() ? std::nullopt : std::optional(end.get<std::int64_t>()),
        .hint = hint(line.at("hint").get<std::string>()),
    };
    by_id.insert_or_assign(intent.intent_id, std::move(intent));
  });
  std::vector<TimedIntent> intents;
  intents.reserve(by_id.size());
  for (auto& [id, intent] : by_id) {
    intents.push_back(std::move(intent));
  }
  return intents;
}

// A JSON value that may replace `current`: the same type, or any number for a floating field.
bool same_type(const json& value, const json& current) {
  if (current.is_number_float()) {
    return value.is_number();
  }
  if (current.is_number_integer()) {
    return value.is_number_integer();
  }
  return value.type() == current.type();
}

void write_file(const fs::path& file, const std::string& text) {
  std::ofstream out(file);
  out << text << '\n';
  out.close();
  if (!out) {
    throw std::runtime_error("cannot write " + file.string());
  }
}

}  // namespace

std::vector<std::string> read_script(const fs::path& file) {
  std::ifstream in = open_for_reading(file);
  std::vector<std::string> lines;
  std::size_t number = 0;
  for (std::string line; std::getline(in, line);) {
    ++number;
    // report.json echoes the script, and its JSON writer rejects invalid UTF-8; reject it here,
    // where the file and line are known.
    located(std::format("{}:{}", file.string(), number),
            [&] { static_cast<void>(json(line).dump()); });
    if (line.find_first_not_of(" \t\r") != std::string::npos) {
      lines.push_back(line);
    }
  }
  return lines;
}

SessionDir read_session_dir(const fs::path& dir) {
  SessionDir session;
  // Normalized so "." and a trailing slash name the directory they stand for.
  const fs::path named = fs::absolute(dir).lexically_normal();
  session.session_id = (named.has_filename() ? named : named.parent_path()).filename().string();
  SceneLog scenes = read_scenes(dir / "scenes.jsonl");
  UtteranceLog utterances = read_utterances(dir / "utterances.jsonl");
  session.media_end_ms = std::max(scenes.last_t_ms, utterances.last_t_ms);
  if (const fs::path file = dir / "summary.json"; fs::exists(file)) {
    const SummaryFile summary = read_summary(file);
    session.summary = summary.summary;
    session.media_end_ms = summary.media_end_ms;
  }
  if (!scenes.scenes.empty()) {
    scenes.scenes.back().t_end_ms = session.media_end_ms;
  }
  session.snapshot = {.scenes = std::move(scenes.scenes), .finals = std::move(utterances.finals)};
  session.ocr_skipped_scenes = scenes.ocr_skipped;
  if (const fs::path file = dir / "session.json"; fs::exists(file)) {
    session.wall = read_wall_clock(file);
  }
  if (const fs::path file = dir / "intents.jsonl"; fs::exists(file)) {
    session.intents = read_intents(file);
  }
  if (const fs::path file = dir / "analyze.json"; fs::exists(file)) {
    const json input = read_json(file);
    session.input = located(file.string(), [&] { return input.get<AnalyzeInput>(); });
  }
  if (const fs::path file = dir / "script.txt"; fs::exists(file)) {
    session.script = read_script(file);
  }
  return session;
}

Report analyze_session(const SessionDir& session, const Thresholds& thresholds) {
  Units units = HeardSentences{};
  if (!session.intents.empty()) {
    units = TimedIntents{.intents = session.intents, .now_ms = session.media_end_ms};
  } else if (!session.script.empty()) {
    units = ScriptLines{session.script};
  }
  return analyze(session.snapshot, units, thresholds);
}

void write_analyze_inputs(const fs::path& dir, const AnalyzeInput& input,
                          const std::optional<fs::path>& script) {
  write_file(dir / "analyze.json", json(input).dump());
  // A reused directory may hold an earlier run's script; this run's report must not read it.
  if (script) {
    fs::copy_file(*script, dir / "script.txt", fs::copy_options::overwrite_existing);
  } else {
    fs::remove(dir / "script.txt");
  }
}

void remove_run_outputs(const fs::path& dir) {
  constexpr std::array<std::string_view, 9> kRunOutputs{
      "metrics.jsonl", "scenes.jsonl", "utterances.jsonl", "alignments.jsonl", "intents.jsonl",
      "summary.json",  "report.json",  "analyze.json",     "script.txt",
  };
  for (const std::string_view name : kRunOutputs) {
    fs::remove(dir / name);
  }
}

namespace {

// Fractions are in [0, 1] and T_conf divides, so it is above 0. Times stay within the 600 s kept in
// memory (D-9), which also keeps the window arithmetic far from overflow.
constexpr std::int64_t kMaxThresholdMs = 600'000;

void check_ranges(const Thresholds& t) {
  const auto fraction = [](const char* key, double v, bool zero_ok) {
    if (!(zero_ok ? v >= 0 : v > 0) || v > 1) {
      throw std::invalid_argument(std::format("{} must be in {}0, 1]", key, zero_ok ? "[" : "("));
    }
  };
  const auto ms = [](const char* key, std::int64_t v) {
    if (v < 0 || v > kMaxThresholdMs) {
      throw std::invalid_argument(std::format("{} must be in [0, {}]", key, kMaxThresholdMs));
    }
  };
  fraction("term_match", t.term_match, true);
  fraction("sync", t.sync, true);
  fraction("coverage", t.coverage, true);
  fraction("heard_line", t.heard_line, true);
  fraction("ocr_confidence", t.ocr_confidence, false);
  ms("window_ms", t.window_ms);
  ms("dtw_report_ms", t.dtw_report_ms);
  if (!(t.dtw_lambda_per_s >= 0)) {
    throw std::invalid_argument("dtw_lambda_per_s must be at least 0");
  }
}

}  // namespace

Thresholds read_thresholds(const fs::path& file) {
  const json given = read_json(file);
  return located(file.string(), [&] {
    if (!given.is_object()) {
      throw std::invalid_argument("thresholds must be a JSON object");
    }
    json merged = kThresholds;
    for (const auto& [key, value] : given.items()) {
      if (!merged.contains(key)) {
        throw std::invalid_argument("unknown threshold " + key);
      }
      if (!same_type(value, merged.at(key))) {
        throw std::invalid_argument(
            std::format("{} must be a {}", key, merged.at(key).type_name()));
      }
      merged.at(key) = value;
    }
    const auto thresholds = merged.get<Thresholds>();
    check_ranges(thresholds);
    return thresholds;
  });
}

}  // namespace democue::compare
