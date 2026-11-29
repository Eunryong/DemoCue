#include "dev_ocr.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <ratio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "democue/ocr.h"
#include "ocr_eval.h"

namespace democue::dev {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr double kP50 = 50;
constexpr double kP95 = 95;
constexpr double kPercent = 100;

struct Sample {
  std::string name;
  std::vector<LabelLine> labels;
  cv::Mat image;
};

struct Result {
  ImageScore score;
  std::size_t blocks = 0;
  double detect_ms = 0;
  double recognize_ms = 0;
};

double ms_since(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

double ratio(std::size_t num, std::size_t den) {
  return den == 0 ? 0 : static_cast<double>(num) / static_cast<double>(den);
}

std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw std::runtime_error("cannot read " + path.string());
  }
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Every label file needs its image; images and labels are decoded before any timing starts.
std::vector<Sample> load_samples(const DevOcrArgs& args) {
  std::vector<fs::path> label_files;
  for (const auto& entry : fs::directory_iterator(args.labels)) {
    if (entry.path().extension() == ".txt") {
      label_files.push_back(entry.path());
    }
  }
  std::ranges::sort(label_files);
  std::vector<Sample> samples;
  for (const auto& label_file : label_files) {
    auto labels = parse_labels(read_file(label_file));
    if (!labels) {
      throw std::runtime_error("label file is not valid UTF-8: " + label_file.string());
    }
    const fs::path image_file = args.images / label_file.stem().concat(".png");
    cv::Mat image = cv::imread(image_file.string(), cv::IMREAD_COLOR);
    if (image.empty()) {
      throw std::runtime_error("cannot read image " + image_file.string());
    }
    samples.push_back({
        .name = label_file.stem().string(),
        .labels = std::move(*labels),
        .image = std::move(image),
    });
  }
  if (samples.empty()) {
    throw std::runtime_error("no label files in " + args.labels.string());
  }
  return samples;
}

void dump_blocks(const fs::path& file, const std::vector<OcrBlock>& blocks,
                 const std::vector<std::size_t>& order) {
  std::ofstream out(file);
  for (const std::size_t i : order) {
    const OcrBlock& b = blocks.at(i);
    const auto& [tl, tr, br, bl] = b.box;
    out << b.confidence << '\t' << tl.x << ',' << tl.y << ',' << br.x << ',' << br.y << '\t'
        << b.text << '\n';
  }
  if (!out) {
    throw std::runtime_error("cannot write " + file.string());
  }
}

Result run_one(OcrEngine& engine, const Sample& sample, const DevOcrArgs& args) {
  const auto start = Clock::now();
  const std::vector<Quad> boxes = engine.detect(sample.image);
  const double detect_ms = ms_since(start);
  const auto recognize_start = Clock::now();
  const std::vector<OcrBlock> blocks = engine.recognize(sample.image, boxes);
  const double recognize_ms = ms_since(recognize_start);

  const std::vector<std::size_t> order = reading_order(blocks);
  std::vector<std::u32string> texts;
  for (const std::size_t i : order) {
    auto text = decode_utf8(blocks.at(i).text);
    if (!text) {
      throw std::runtime_error("recognizer produced invalid UTF-8; check the dictionary file");
    }
    texts.push_back(std::move(*text));
  }
  if (args.dump) {
    dump_blocks(*args.dump / (sample.name + ".txt"), blocks, order);
  }
  return {
      .score = score_image(sample.labels, texts),
      .blocks = blocks.size(),
      .detect_ms = detect_ms,
      .recognize_ms = recognize_ms,
  };
}

void print_row(const std::string& name, const Result& r) {
  const ImageScore& s = r.score;
  std::cout << name << '\t' << s.label_chars << '\t' << s.distance << '\t'
            << kPercent * ratio(s.distance, s.label_chars) << '\t'
            << kPercent * ratio(s.recognition_distance, s.label_chars) << '\t'
            << kPercent * ratio(s.noise_chars, s.ocr_chars) << '\t' << s.key_recalled << '/'
            << s.key_total << '\t' << r.blocks << '\t' << r.detect_ms << '\t' << r.recognize_ms
            << '\t' << r.detect_ms + r.recognize_ms << '\n';
}

void print_summary(const DevOcrArgs& args, const std::vector<Result>& results, double load_ms) {
  ImageScore total;
  std::vector<double> ms;
  for (const auto& r : results) {
    total += r.score;
    ms.push_back(r.detect_ms + r.recognize_ms);
  }
  std::cout << "\nmodels\t" << args.detector.filename().string() << '\t'
            << args.recognizer.filename().string() << '\t' << args.dictionary.filename().string()
            << '\n'
            << "images\t" << results.size() << '\n'
            << "cer_percent\t" << kPercent * ratio(total.distance, total.label_chars) << '\t'
            << total.distance << '/' << total.label_chars << '\n'
            << "cer_recognition_percent\t"
            << kPercent * ratio(total.recognition_distance, total.label_chars) << '\t'
            << total.recognition_distance << '/' << total.label_chars << '\n'
            << "noise_percent\t" << kPercent * ratio(total.noise_chars, total.ocr_chars) << '\t'
            << total.noise_chars << '/' << total.ocr_chars << '\n'
            << "key_recall_percent\t" << kPercent * ratio(total.key_recalled, total.key_total)
            << '\t' << total.key_recalled << '/' << total.key_total << '\n'
            << "ms_p50\t" << percentile(ms, kP50) << '\n'
            << "ms_p95\t" << percentile(ms, kP95) << '\n'
            << "ms_max\t" << *std::ranges::max_element(ms) << '\n'
            << "model_load_ms\t" << load_ms << '\n'
            << "onnxruntime\t" << Ort::GetVersionString() << "\topencv\t" << cv::getVersionString()
            << '\n';
}

}  // namespace

void run_dev_ocr(const DevOcrArgs& args) {
  const std::vector<Sample> samples = load_samples(args);
  const auto load_start = Clock::now();
  OnnxRuntimeOcrEngine engine(
      {.detector = args.detector, .recognizer = args.recognizer, .dictionary = args.dictionary});
  const double load_ms = ms_since(load_start);
  if (args.dump) {
    fs::create_directories(*args.dump);
  }
  // The first inference allocates network buffers; keep it out of the timed runs.
  engine.recognize(samples.front().image, engine.detect(samples.front().image));

  std::cout << "image\tlabel_chars\tdistance\tcer_percent\tcer_recognition_percent\tnoise_"
               "percent\tkey\tblocks\t"
               "detect_ms\trecognize_ms\ttotal_ms\n";
  std::vector<Result> results;
  for (const auto& sample : samples) {
    results.push_back(run_one(engine, sample, args));
    print_row(sample.name, results.back());
  }
  print_summary(args, results, load_ms);
}

}  // namespace democue::dev
