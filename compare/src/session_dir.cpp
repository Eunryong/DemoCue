#include "democue/compare/session_dir.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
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

template <class OnLine>
void for_each_json_line(const fs::path& file, OnLine on_line) {
  std::ifstream in = open_for_reading(file);
  std::size_t number = 0;
  for (std::string line; std::getline(in, line);) {
    ++number;
    located(std::format("{}:{}", file.string(), number), [&] { on_line(json::parse(line)); });
  }
}

// The axis-aligned box around a logged quad, [[x, y] x 4].
Box bounding_box(const json& quad) {
  constexpr std::size_t kCorners = 4;
  if (quad.size() != kCorners) {
    throw std::invalid_argument("a box needs 4 corners");
  }
  float min_x = std::numeric_limits<float>::max();
  float min_y = min_x;
  float max_x = std::numeric_limits<float>::lowest();
  float max_y = max_x;
  for (const json& corner : quad) {
    const auto x = corner.at(0).get<float>();
    const auto y = corner.at(1).get<float>();
    min_x = std::min(min_x, x);
    min_y = std::min(min_y, y);
    max_x = std::max(max_x, x);
    max_y = std::max(max_y, y);
  }
  const auto x = static_cast<int>(std::floor(min_x));
  const auto y = static_cast<int>(std::floor(min_y));
  return {
      .x = x,
      .y = y,
      .w = static_cast<int>(std::ceil(max_x)) - x,
      .h = static_cast<int>(std::ceil(max_y)) - y,
  };
}

OcrResult ocr_result(const json& line) {
  const json& image = line.at("image");
  OcrResult ocr{.image_w = image.at(0).get<int>(), .image_h = image.at(1).get<int>(), .blocks = {}};
  for (const json& block : line.at("blocks")) {
    ocr.blocks.push_back({
        .text = block.at("text").get<std::string>(),
        .confidence = block.at("confidence").get<float>(),
        .box = bounding_box(block.at("box")),
    });
  }
  return ocr;
}

// scene_start opens a scene that ends at the next start; OCR events arrive later from T3 and name
// their scene.
std::vector<Scene> read_scenes(const fs::path& file, std::int64_t media_end_ms) {
  std::vector<Scene> scenes;
  for_each_json_line(file, [&](const json& line) {
    const auto event = line.at("event").get<std::string>();
    if (event == "scene_start") {
      const auto t_ms = line.at("t_ms").get<std::int64_t>();
      if (!scenes.empty()) {
        scenes.back().t_end_ms = t_ms;
      }
      scenes.push_back({
          .scene_id = line.at("scene_id").get<std::int64_t>(),
          .t_start_ms = t_ms,
          .t_end_ms = media_end_ms,
          .ocr = NoOcr::kUnstable,
      });
    } else if (event == "scene_ocr") {
      const auto id = line.at("scene_id").get<std::int64_t>();
      auto newest_first = scenes | std::views::reverse;
      const auto scene = std::ranges::find(newest_first, id, &Scene::scene_id);
      if (scene == newest_first.end()) {
        throw std::invalid_argument(std::format("scene_ocr for unknown scene {}", id));
      }
      const auto status = line.at("ocr_status").get<std::string>();
      if (status == "ready") {
        scene->ocr = ocr_result(line);
      } else if (status == "dropped") {
        scene->ocr = NoOcr::kDropped;
      } else {
        throw std::invalid_argument("unknown ocr_status " + status);
      }
    } else if (event != "scene_stable") {
      throw std::invalid_argument("unknown event " + event);
    }
  });
  return scenes;
}

std::vector<Utterance> read_finals(const fs::path& file) {
  std::vector<Utterance> finals;
  for_each_json_line(file, [&](const json& line) {
    if (line.at("status").get<std::string>() != "final") {
      return;
    }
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
      });
    }
    finals.push_back(std::move(u));
  });
  return finals;
}

void read_summary(const fs::path& file, SessionDir& session) {
  const json summary = read_json(file);
  located(file.string(), [&] {
    const json& counts = summary.at("counts");
    session.wall_time_ms = summary.at("duration_ms").get<std::int64_t>();
    session.media_end_ms = summary.at("media_end_ms").get<std::int64_t>();
    session.asr_gap_ms = counts.at("asr_audio_skipped_ms").get<std::int64_t>();
    session.dropped_total = 0;
    for (const std::string_view counter : kDropCounters) {
      session.dropped_total += counts.at(counter).get<std::uint64_t>();
    }
  });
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
  read_summary(dir / "summary.json", session);
  session.snapshot.scenes = read_scenes(dir / "scenes.jsonl", session.media_end_ms);
  session.snapshot.finals = read_finals(dir / "utterances.jsonl");
  if (const fs::path file = dir / "analyze.json"; fs::exists(file)) {
    const json input = read_json(file);
    session.input = located(file.string(), [&] { return input.get<AnalyzeInput>(); });
  }
  if (const fs::path file = dir / "script.txt"; fs::exists(file)) {
    session.script = read_script(file);
  }
  return session;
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

void remove_analyze_inputs(const fs::path& dir) {
  fs::remove(dir / "analyze.json");
  fs::remove(dir / "script.txt");
}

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
    return merged.get<Thresholds>();
  });
}

}  // namespace democue::compare
