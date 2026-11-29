#include "dev_bench.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <opencv2/core.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "democue/speech.h"
#include "ocr_eval.h"
#include "scene_eval.h"

namespace democue::dev {

namespace {

namespace fs = std::filesystem;

constexpr std::int64_t kToleranceMs = 100;  // design.md 10.5: ±3 frames at 30 fps
constexpr double kMsPerSecond = 1000;
constexpr double kP50 = 50;
constexpr double kP95 = 95;

using Storage = cv::FileStorage;
// NOLINTNEXTLINE(bugprone-signed-bitwise): OpenCV declares these mode flags in a plain int enum.
constexpr int kReadJsonText = Storage::READ | Storage::MEMORY | Storage::FORMAT_JSON;

cv::FileStorage parse_json(const std::string& text, const std::string& what) {
  const cv::FileStorage fs(text, kReadJsonText);
  if (!fs.isOpened()) {
    throw std::runtime_error("not JSON: " + what);
  }
  return fs;
}

std::vector<cv::FileStorage> read_json_lines(const fs::path& file) {
  std::ifstream in(file);
  if (!in) {
    throw std::runtime_error("cannot read " + file.string());
  }
  std::vector<cv::FileStorage> records;
  for (std::string line; std::getline(in, line);) {
    records.push_back(parse_json(line, file.string()));
  }
  return records;
}

std::string read_text(const fs::path& file) {
  std::ifstream in(file);
  if (!in) {
    throw std::runtime_error("cannot read " + file.string());
  }
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

cv::FileStorage read_json(const fs::path& file) {
  return parse_json(read_text(file), file.string());
}

SceneLabels read_labels(const fs::path& file) {
  const cv::FileStorage fs = read_json(file);
  SceneLabels labels;
  for (const auto& t : fs["transitions"]) {
    labels.transitions.push_back({
        .start_ms = static_cast<int>(t["start_ms"]),
        .end_ms = static_cast<int>(t["end_ms"]),
        .cut = static_cast<std::string>(t["kind"]) == "cut",
    });
  }
  for (const auto& u : fs["unlabeled"]) {
    labels.unlabeled.push_back(
        {.start_ms = static_cast<int>(u["start_ms"]), .end_ms = static_cast<int>(u["end_ms"])});
  }
  return labels;
}

void print_latency(const char* name, const cv::FileNode& s) {
  std::cout << name << "\tp50 " << static_cast<int>(s["p50"]) << "\tp95 "
            << static_cast<int>(s["p95"]) << "\tmax " << static_cast<int>(s["max"]) << "\tcount "
            << static_cast<int>(s["count"]) << '\n';
}

void print_summary(const cv::FileStorage& summary) {
  const cv::FileNode counts = summary["counts"];
  std::cout << "duration_s\t" << static_cast<int>(summary["duration_ms"]) / kMsPerSecond << '\n'
            << "frames_in\t" << static_cast<int>(counts["frames_in"]) << '\n'
            << "frames_processed\t" << static_cast<int>(counts["frames_processed"]) << '\n'
            << "frames_dropped.queue_full\t" << static_cast<int>(counts["frames_dropped"]) << '\n'
            << "log_dropped\t" << static_cast<int>(counts["log_dropped"]) << '\n'
            << "ocr_dropped.queue_full\t" << static_cast<int>(counts["ocr_dropped_queue_full"])
            << '\n'
            << "ocr_dropped.superseded\t" << static_cast<int>(counts["ocr_dropped_superseded"])
            << '\n';
  print_latency("latency.vision_ms", summary["latency_ms"]["vision"]);
  print_latency("latency.decode_late_ms", summary["latency_ms"]["decode_late"]);
}

// The last line covers only the moments after the input ended, so it is left out of the rates.
void print_metrics(const std::vector<cv::FileStorage>& lines) {
  if (lines.size() < 2) {
    throw std::runtime_error("metrics.jsonl has no full second");
  }
  double fps_sum = 0;
  double fps_min = static_cast<double>(lines.front()["fps"]["vision"]);
  int queue_max = 0;
  for (const cv::FileStorage& line : std::span(lines).first(lines.size() - 1)) {
    const double fps = static_cast<double>(line["fps"]["vision"]);
    fps_sum += fps;
    fps_min = std::min(fps_min, fps);
    queue_max = std::max(queue_max, static_cast<int>(line["queue"]["frame"]));
  }
  const auto seconds = static_cast<double>(lines.size() - 1);
  std::cout << "fps.vision_mean\t" << fps_sum / seconds << "\tover " << lines.size() - 1 << " s\n"
            << "fps.vision_min\t" << fps_min << '\n'
            << "queue.frame_max\t" << queue_max << '\n';
}

double ratio(std::size_t num, std::size_t den) {
  return den == 0 ? 0 : static_cast<double>(num) / static_cast<double>(den);
}

// Scene starts after the first, in time order, and the number of scenes that never settled.
struct SceneLog {
  std::vector<std::int64_t> starts;
  std::size_t cuts = 0;
  std::size_t unstable = 0;
};

// Stable scenes and the parts of each OCR latency: scene start to stable, stable to OCR start
// (frame queue, T2 and OCR queue wait, decoder lateness), detection and recognition. P2
// (design.md 9.4) counts from stable. The parts add up only at speed 1.0, where frame time and
// session time share one axis.
struct OcrLog {
  std::size_t stable = 0;
  std::size_t ready = 0;
  std::size_t dropped = 0;
  std::vector<double> latency;
  std::vector<double> from_stable;
  std::vector<double> start_to_stable;
  std::vector<double> stable_to_ocr_start;
  std::vector<double> detect;
  std::vector<double> recognize;
};

OcrLog read_ocr(const std::vector<cv::FileStorage>& events) {
  OcrLog log;
  std::map<int, int> start_ms;
  std::map<int, int> stable_ms;
  for (const auto& e : events) {
    const auto event = static_cast<std::string>(e["event"]);
    const int scene = static_cast<int>(e["scene_id"]);
    if (event == "scene_start") {
      start_ms.insert_or_assign(scene, static_cast<int>(e["t_ms"]));
    } else if (event == "scene_stable") {
      stable_ms.insert_or_assign(scene, static_cast<int>(e["t_ms"]));
      ++log.stable;
    } else if (static_cast<std::string>(e["ocr_status"]) == "dropped") {
      ++log.dropped;
    } else if (static_cast<std::string>(e["ocr_status"]) == "ready") {
      ++log.ready;
      if (e["ocr_latency_ms"].empty()) {
        continue;  // speed=max: no latency
      }
      if (!start_ms.contains(scene) || !stable_ms.contains(scene)) {
        throw std::runtime_error(
            "scenes.jsonl has an OCR result but no start or stable line for "
            "scene " +
            std::to_string(scene));
      }
      const double latency = static_cast<int>(e["ocr_latency_ms"]);
      const double settle = stable_ms.at(scene) - start_ms.at(scene);
      const double detect = static_cast<int>(e["detect_ms"]);
      const double recognize = static_cast<int>(e["recognize_ms"]);
      log.latency.push_back(latency);
      log.from_stable.push_back(latency - settle);
      log.start_to_stable.push_back(settle);
      log.stable_to_ocr_start.push_back(latency - settle - detect - recognize);
      log.detect.push_back(detect);
      log.recognize.push_back(recognize);
    }
  }
  return log;
}

void print_ms(const char* name, const std::vector<double>& values) {
  if (values.empty()) {
    return;
  }
  std::cout << name << "\tp50 " << percentile(values, kP50) << "\tp95 " << percentile(values, kP95)
            << "\tmax " << std::ranges::max(values) << '\n';
}

void print_ocr(const OcrLog& log) {
  std::cout << "scenes_stable\t" << log.stable << "\nocr_ready\t" << log.ready << "\nocr_dropped\t"
            << log.dropped << "\nocr_dropped_per_stable\t" << ratio(log.dropped, log.stable)
            << '\n';
  print_ms("ocr_latency_ms", log.latency);
  print_ms("ocr_latency_from_stable_ms", log.from_stable);
  print_ms("part.start_to_stable_ms", log.start_to_stable);
  print_ms("part.stable_to_ocr_start_ms", log.stable_to_ocr_start);
  print_ms("part.detect_ms", log.detect);
  print_ms("part.recognize_ms", log.recognize);
}

SceneLog read_scenes(const std::vector<cv::FileStorage>& events) {
  SceneLog log;
  bool open_scene_stable = true;
  for (const auto& e : events) {
    const auto event = static_cast<std::string>(e["event"]);
    if (event == "scene_ocr") {
      continue;
    }
    if (event == "scene_stable") {
      open_scene_stable = true;
      continue;
    }
    const auto transition = static_cast<std::string>(e["transition"]);
    if (transition != "start") {
      log.starts.push_back(static_cast<int>(e["t_ms"]));
      log.cuts += transition == "cut" ? 1 : 0;
    }
    log.unstable += open_scene_stable ? 0 : 1;
    open_scene_stable = false;
  }
  log.unstable += open_scene_stable ? 0 : 1;
  return log;
}

void print_scores(const SceneLog& scenes, const SceneLabels& labels) {
  const SceneScore s = score_scenes(scenes.starts, labels, kToleranceMs);
  std::cout << "scene_true_pos\t" << s.true_pos << "\nscene_false_pos\t" << s.false_pos
            << "\nscene_false_neg\t" << s.false_neg << "\nscene_ignored_unlabeled\t" << s.ignored
            << "\nscene_precision\t" << ratio(s.true_pos, s.true_pos + s.false_pos)
            << "\nscene_recall\t" << ratio(s.true_pos, s.true_pos + s.false_neg) << "\ncut_recall\t"
            << s.cut_found << '/' << s.cut_total << "\ngradual_recall\t" << s.gradual_found << '/'
            << s.gradual_total << "\ntolerance_ms\t" << kToleranceMs << '\n';
}

}  // namespace

std::vector<TimelineEntry> read_timeline(const fs::path& file) {
  // cv::FileStorage needs an object at the top level, and timeline.json is an array.
  const cv::FileStorage fs = parse_json("{\"entries\":" + read_text(file) + "}", file.string());
  std::vector<TimelineEntry> out;
  for (const auto& e : fs["entries"]) {
    out.push_back({
        .intent =
            {
                .intent_id = std::ssize(out),
                .text = static_cast<std::string>(e["narration"]),
                .t_start_ms = std::llround(static_cast<double>(e["start"]) * kMsPerSecond),
                .t_end_ms = std::llround(static_cast<double>(e["end"]) * kMsPerSecond),
            },
        .expected = e["expected"].empty() ? "" : static_cast<std::string>(e["expected"]),
    });
    if (out.back().intent.text.empty() ||
        out.back().intent.t_end_ms <= out.back().intent.t_start_ms) {
      throw std::runtime_error("sentence without narration or time in " + file.string());
    }
  }
  return out;
}

void run_dev_bench(const DevBenchArgs& args) {
  print_summary(read_json(args.log_dir / "summary.json"));
  print_metrics(read_json_lines(args.log_dir / "metrics.jsonl"));
  const std::vector<cv::FileStorage> events = read_json_lines(args.log_dir / "scenes.jsonl");
  const SceneLog scenes = read_scenes(events);
  std::cout << "scene_changes\t" << scenes.starts.size() << "\tcut " << scenes.cuts
            << "\nscenes_unstable\t" << scenes.unstable << '\n';
  print_ocr(read_ocr(events));
  if (args.labels) {
    print_scores(scenes, read_labels(*args.labels));
  }
}

}  // namespace democue::dev
