#include "dev_bench.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <opencv2/core.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "asr_eval.h"
#include "democue/audio_ring.h"
#include "democue/compare/align.h"
#include "democue/shared/log_names.h"
#include "democue/shared/report_names.h"
#include "democue/shared/units.h"
#include "democue/shared/wire_name.h"
#include "democue/sources.h"
#include "democue/speech.h"
#include "ocr_eval.h"
#include "scene_eval.h"

namespace democue::dev {

namespace {

namespace fs = std::filesystem;

constexpr std::int64_t kToleranceMs = 100;  // design.md 10.5: ±3 frames at 30 fps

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
        .cut = static_cast<std::string>(t["kind"]) == wire_name(Transition::kCut),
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
            << '\n'
            << "audio_dropped_samples\t" << static_cast<int>(counts["audio_dropped_samples"])
            << '\n'
            << "asr_partial_skipped\t" << static_cast<int>(counts["asr_partial_skipped"]) << '\n'
            << "asr_audio_skipped_ms\t" << static_cast<int>(counts["asr_audio_skipped_ms"]) << '\n';
  print_latency("latency.vision_ms", summary["latency_ms"]["vision"]);
  print_latency("latency.decode_late_ms", summary["latency_ms"]["decode_late"]);
  print_latency("latency.audio_late_ms", summary["latency_ms"]["audio_late"]);
}

// The last line covers only the moments after the input ended, so it is left out of the rates.
void print_metrics(const std::vector<cv::FileStorage>& lines) {
  if (lines.size() < 2) {
    std::cout << "fps.vision_mean\t-\tover 0 s\n";  // a speed=max run can end within a second
    return;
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
  // Lines are 1 s apart; a longer gap means the process was suspended (host sleep) or starved,
  // and timings across it are not valid.
  int gap_max = 0;
  for (std::size_t i = 1; i < lines.size(); ++i) {
    gap_max = std::max(
        gap_max, static_cast<int>(lines.at(i)["t_ms"]) - static_cast<int>(lines.at(i - 1)["t_ms"]));
  }
  const auto seconds = static_cast<double>(lines.size() - 1);
  std::cout << "fps.vision_mean\t" << fps_sum / seconds << "\tover " << lines.size() - 1 << " s\n"
            << "fps.vision_min\t" << fps_min << '\n'
            << "queue.frame_max\t" << queue_max << '\n'
            << "metrics_gap_max_ms\t" << gap_max << '\n';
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

// Stable scenes and the parts of each OCR latency in session time: scene start to stable, stable
// to OCR start (frame queue, T2 and OCR queue wait, decoder lateness), detection and recognition.
// P2 (design.md 9.4) counts from stable. Scene events carry media time, which the playback speed
// turns into session time.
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

OcrLog read_ocr(const std::vector<cv::FileStorage>& events, double speed) {
  OcrLog log;
  std::map<int, int> start_ms;
  std::map<int, int> stable_ms;
  for (const auto& e : events) {
    const auto event = static_cast<std::string>(e["event"]);
    const int scene = static_cast<int>(e["scene_id"]);
    if (event == wire_name(LogEvent::kSceneStart)) {
      start_ms.insert_or_assign(scene, static_cast<int>(e["t_ms"]));
    } else if (event == wire_name(LogEvent::kSceneStable)) {
      stable_ms.insert_or_assign(scene, static_cast<int>(e["t_ms"]));
      ++log.stable;
    } else if (static_cast<std::string>(e["ocr_status"]) == wire_name(OcrStatus::kDropped)) {
      ++log.dropped;
    } else if (static_cast<std::string>(e["ocr_status"]) == wire_name(OcrStatus::kReady)) {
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
      const double settle = (stable_ms.at(scene) - start_ms.at(scene)) / speed;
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
    if (event == wire_name(LogEvent::kSceneOcr)) {
      continue;
    }
    if (event == wire_name(LogEvent::kSceneStable)) {
      open_scene_stable = true;
      continue;
    }
    const auto transition = static_cast<std::string>(e["transition"]);
    if (transition != wire_name(Transition::kStart)) {
      log.starts.push_back(static_cast<int>(e["t_ms"]));
      log.cuts += transition == wire_name(Transition::kCut) ? 1 : 0;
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

void print_exact(const char* name, const ExactStats& s) {
  std::cout << name << "\tp50 " << s.p50 << "\tp95 " << s.p95 << "\tmax " << s.max << "\tcount "
            << s.count << '\n';
}

// The finals of utterances.jsonl with their exact latency and decode time; histograms cap at
// 2000 ms (metrics.h), so P3 is read from these records.
struct AsrLog {
  std::vector<Utterance> finals;
  std::size_t partials = 0;
  std::vector<std::int64_t> latency_ms;
  std::vector<std::int64_t> decode_ms;
};

AsrLog read_utterances(const std::vector<cv::FileStorage>& lines) {
  AsrLog log;
  for (const cv::FileStorage& line : lines) {
    if (static_cast<std::string>(line["status"]) != wire_name(UtteranceStatus::kFinal)) {
      ++log.partials;
      continue;
    }
    // Only what the scoring reads: the words, the latency and the decode time.
    Utterance u;
    u.final = FinalInfo{.asr_latency_ms = {}, .decode_ms = static_cast<int>(line["decode_ms"])};
    for (const auto& w : line["words"]) {
      u.words.push_back({
          .text = static_cast<std::string>(w["text"]),
          .t_start_ms = static_cast<int>(w["t_start_ms"]),
          .t_end_ms = static_cast<int>(w["t_end_ms"]),
          .prob = static_cast<float>(w["prob"]),
          .morphs = {},
      });
    }
    if (!line["asr_latency_ms"].isNone()) {
      u.final->asr_latency_ms = static_cast<int>(line["asr_latency_ms"]);
      log.latency_ms.push_back(*u.final->asr_latency_ms);
    }
    log.decode_ms.push_back(u.final->decode_ms);
    log.finals.push_back(std::move(u));
  }
  return log;
}

// ASR quality: the whole script against every final at T_word = 1.0, so each slip counts; the
// errors are listed for cause analysis.
void print_wer(const std::vector<TimelineEntry>& timeline, const std::vector<Utterance>& finals) {
  std::string script;
  for (const TimelineEntry& e : timeline) {
    script += e.intent.text + ' ';
  }
  const compare::ScriptAlignment a =
      compare::align_script(script, finals, compare::kStrictThresholds);
  std::cout << "wer_strict\t" << a.wer << "\tS " << a.substituted << "\tD " << a.missing << "\tI "
            << a.inserted << "\tscript_words " << a.matched + a.substituted + a.missing << '\n';
  for (const compare::WordDiff& d : a.diffs) {
    if (d.kind == DiffKind::kSubstituted) {
      std::cout << "wer_error\tsubstituted\t" << d.intended << '\t' << d.heard << '\n';
    } else if (d.kind == DiffKind::kMissing) {
      std::cout << "wer_error\tmissing\t" << d.intended << '\n';
    } else if (d.kind == DiffKind::kInserted) {
      std::cout << "wer_error\tinserted\t\t" << d.heard << '\n';
    }
  }
}

// Comparison 1 as T5 logged it (the last alignment per intent) against the expected differences.
void print_diff_scores(const std::vector<TimelineEntry>& timeline,
                       const std::vector<cv::FileStorage>& alignments) {
  std::map<std::int64_t, std::vector<std::string>> reported;
  for (const cv::FileStorage& line : alignments) {
    std::vector<std::string>& labels =
        reported.insert_or_assign(static_cast<int>(line["intent_id"]), std::vector<std::string>{})
            .first->second;
    for (const auto& d : line["diffs"]) {
      labels.push_back(diff_label(static_cast<std::string>(d["kind"]),
                                  static_cast<std::string>(d["intended"]),
                                  static_cast<std::string>(d["heard"])));
    }
  }
  std::size_t tp = 0;
  std::size_t fp = 0;
  std::size_t fn = 0;
  for (const TimelineEntry& e : timeline) {
    const auto it = reported.find(e.intent.intent_id);
    const DiffScore s = score_diffs(it == reported.end() ? std::vector<std::string>{} : it->second,
                                    expected_labels(e.expected));
    tp += s.true_pos.size();
    fp += s.false_pos.size();
    fn += s.false_neg.size();
    for (const std::string& label : s.false_pos) {
      std::cout << "diff_false_pos\tintent " << e.intent.intent_id << '\t' << label << '\n';
    }
    for (const std::string& label : s.false_neg) {
      std::cout << "diff_false_neg\tintent " << e.intent.intent_id << '\t' << label << '\n';
    }
  }
  std::cout << "diff_true_pos\t" << tp << "\ndiff_false_pos\t" << fp << "\ndiff_false_neg\t" << fn
            << "\ndiff_precision\t" << ratio(tp, tp + fp) << "\ndiff_recall\t" << ratio(tp, tp + fn)
            << '\n';
}

void print_edge_stats(const char* name, const std::vector<std::int64_t>& errors) {
  std::vector<std::int64_t> abs_errors;
  double sum = 0;
  for (const std::int64_t e : errors) {
    abs_errors.push_back(std::abs(e));
    sum += static_cast<double>(e);
  }
  const ExactStats s = exact_stats(abs_errors);
  std::cout << name << "\tabs p50 " << s.p50 << "\tp95 " << s.p95 << "\tmax " << s.max << "\tcount "
            << s.count << "\tmean_signed "
            << std::lround(errors.empty() ? 0 : sum / static_cast<double>(errors.size())) << '\n';
}

// Word edges against the energy anchors of each sentence, searched from its start to the next
// one's. A word belongs to the sentence whose span holds its middle, the spans meeting halfway
// through the silence between sentences: whisper may start a first word before the onset.
void print_edge_errors(const std::vector<TimelineEntry>& timeline,
                       const std::vector<Utterance>& finals, std::span<const float> pcm) {
  std::vector<SpeechAnchors> sentences;
  for (std::size_t k = 0; k < timeline.size(); ++k) {
    const std::int64_t end = k + 1 < timeline.size() ? timeline.at(k + 1).intent.t_start_ms
                                                     : sample_to_ms(std::ssize(pcm));
    if (auto anchors = find_anchors(pcm, timeline.at(k).intent.t_start_ms, end)) {
      sentences.push_back(std::move(*anchors));
    }
  }
  EdgeErrors errors;
  for (std::size_t k = 0; k < sentences.size(); ++k) {
    const SpeechAnchors& a = sentences.at(k);
    const std::int64_t from = k == 0 ? std::numeric_limits<std::int64_t>::min()
                                     : std::midpoint(sentences.at(k - 1).offset_ms, a.onset_ms);
    const std::int64_t to = k + 1 == sentences.size()
                                ? std::numeric_limits<std::int64_t>::max()
                                : std::midpoint(a.offset_ms, sentences.at(k + 1).onset_ms);
    std::vector<Word> words;
    for (const Utterance& u : finals) {
      std::ranges::copy_if(u.words, std::back_inserter(words), [&](const Word& w) {
        const std::int64_t middle = std::midpoint(w.t_start_ms, w.t_end_ms);
        return from <= middle && middle < to;
      });
    }
    add_edge_errors(a, words, errors);
  }
  print_edge_stats("word_edge_error_ms.onset", errors.onset);
  print_edge_stats("word_edge_error_ms.offset", errors.offset);
  print_edge_stats("word_edge_error_ms.pause", errors.pause);
  std::vector<std::int64_t> all = errors.onset;
  all.insert(all.end(), errors.offset.begin(), errors.offset.end());
  all.insert(all.end(), errors.pause.begin(), errors.pause.end());
  print_edge_stats("word_edge_error_ms.all", all);
}

void print_asr(const DevBenchArgs& args) {
  const AsrLog log = read_utterances(read_json_lines(args.log_dir / "utterances.jsonl"));
  if (log.finals.empty() && log.partials == 0) {
    return;
  }
  std::cout << "utterances\tfinal " << log.finals.size() << "\tpartial " << log.partials << '\n';
  print_exact("asr_latency_ms", exact_stats(log.latency_ms));
  print_exact("decode_ms", exact_stats(log.decode_ms));
  if (!args.script) {
    return;
  }
  const std::vector<TimelineEntry> timeline = read_timeline(*args.script);
  print_wer(timeline, log.finals);
  if (std::ranges::any_of(timeline, [](const TimelineEntry& e) { return !e.expected.empty(); })) {
    print_diff_scores(timeline, read_json_lines(args.log_dir / "alignments.jsonl"));
  }
  if (args.audio) {
    print_edge_errors(timeline, log.finals, decode_audio_file(*args.audio));
  }
}

// The playback speed in summary.json: nullopt at speed=max. Logs written before the field existed
// have none; they are read as speed 1.0 with a warning, since their OCR parts are wrong otherwise.
std::optional<double> read_speed(const cv::FileStorage& summary) {
  const cv::FileNode speed = summary["speed"];
  if (speed.empty()) {
    std::cerr << "warning: summary.json has no speed; OCR latency parts assume speed 1.0\n";
    return 1.0;
  }
  if (speed.isNone()) {
    return std::nullopt;
  }
  return static_cast<double>(speed);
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
  const cv::FileStorage summary = read_json(args.log_dir / "summary.json");
  const std::optional<double> speed = read_speed(summary);
  std::cout << "speed\t";
  if (speed) {
    std::cout << *speed << '\n';
  } else {
    std::cout << "max\n";
  }
  print_summary(summary);
  print_metrics(read_json_lines(args.log_dir / "metrics.jsonl"));
  const std::vector<cv::FileStorage> events = read_json_lines(args.log_dir / "scenes.jsonl");
  const SceneLog scenes = read_scenes(events);
  std::cout << "scene_changes\t" << scenes.starts.size() << "\tcut " << scenes.cuts
            << "\nscenes_unstable\t" << scenes.unstable << '\n';
  print_ocr(read_ocr(events, speed.value_or(1.0)));  // speed=max logs no latency to convert
  if (args.labels) {
    print_scores(scenes, read_labels(*args.labels));
  }
  print_asr(args);
}

}  // namespace democue::dev
