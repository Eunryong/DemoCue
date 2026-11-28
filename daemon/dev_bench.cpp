#include "dev_bench.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <opencv2/core.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "scene_eval.h"

namespace democue::dev {

namespace {

namespace fs = std::filesystem;

constexpr std::int64_t kToleranceMs = 100;  // design.md 10.5: ±3 frames at 30 fps
constexpr double kMsPerSecond = 1000;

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

cv::FileStorage read_json(const fs::path& file) {
  std::ifstream in(file);
  if (!in) {
    throw std::runtime_error("cannot read " + file.string());
  }
  return parse_json({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()},
                    file.string());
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
            << "log_dropped\t" << static_cast<int>(counts["log_dropped"]) << '\n';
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

// Scene starts after the first, in time order, and the number of scenes that never settled.
struct SceneLog {
  std::vector<std::int64_t> starts;
  std::size_t cuts = 0;
  std::size_t unstable = 0;
};

SceneLog read_scenes(const std::vector<cv::FileStorage>& events) {
  SceneLog log;
  bool open_scene_stable = true;
  for (const auto& e : events) {
    if (static_cast<std::string>(e["event"]) == "scene_stable") {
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

double ratio(std::size_t num, std::size_t den) {
  return den == 0 ? 0 : static_cast<double>(num) / static_cast<double>(den);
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

void run_dev_bench(const DevBenchArgs& args) {
  print_summary(read_json(args.log_dir / "summary.json"));
  print_metrics(read_json_lines(args.log_dir / "metrics.jsonl"));
  const SceneLog scenes = read_scenes(read_json_lines(args.log_dir / "scenes.jsonl"));
  std::cout << "scene_changes\t" << scenes.starts.size() << "\tcut " << scenes.cuts
            << "\nscenes_unstable\t" << scenes.unstable << '\n';
  if (args.labels) {
    print_scores(scenes, read_labels(*args.labels));
  }
}

}  // namespace democue::dev
