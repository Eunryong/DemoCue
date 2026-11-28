#pragma once

#include <onnxruntime_cxx_api.h>

#include <array>
#include <filesystem>
#include <opencv2/core.hpp>
#include <string>
#include <vector>

namespace democue {

// Corners in image pixels: top-left, top-right, bottom-right, bottom-left.
using Quad = std::array<cv::Point2f, 4>;

struct OcrBlock {
  std::string text;  // UTF-8, concatenated dictionary entries
  float confidence;  // mean probability of the emitted characters, 0 when text is empty
  Quad box;
};

// An ONNX Runtime session and the names of its single input and output.
struct OnnxModel {
  Ort::Session session;
  std::string input;
  std::string output;
};

struct OcrModelPaths {
  std::filesystem::path detector;    // DBNet ONNX (PaddleOCR det)
  std::filesystem::path recognizer;  // PaddleOCR rec ONNX with a CTC head
  std::filesystem::path dictionary;  // one character per line, in class order
};

// Text detection and Korean recognition on ONNX Runtime (design.md 5.4, R-3).
// Concrete type: OpenCV dnn 4.14 cannot run the published recognizers, so there is no second
// engine (docs/decisions/ocr-runtime.md, CONTRIBUTING.md S1).
class OcrEngine {
 public:
  // Loads both models and the dictionary; throws std::runtime_error if any is unusable.
  explicit OcrEngine(const OcrModelPaths& paths);

  // Finds text regions in a BGR image.
  std::vector<Quad> detect(const cv::Mat& bgr);

  // Reads the text inside each box; the result keeps the order of `boxes`.
  std::vector<OcrBlock> recognize(const cv::Mat& bgr, const std::vector<Quad>& boxes);

 private:
  // Declared first: sessions must be destroyed before the environment.
  Ort::Env env_;
  OnnxModel detector_;
  OnnxModel recognizer_;
  std::vector<std::string> classes_;  // index 0 is the CTC blank
  std::vector<float> input_;          // NCHW tensor buffer reused across runs
};

}  // namespace democue
