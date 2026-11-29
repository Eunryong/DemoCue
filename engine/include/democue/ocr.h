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

// Text detection and recognition (design.md 5.4). Abstract so tests can fake model inference
// (CONTRIBUTING.md 5); OpenCV dnn 4.14 cannot run the published recognizers, so ONNX Runtime is
// the only real engine (docs/decisions/ocr-runtime.md).
class OcrEngine {
 public:
  OcrEngine() = default;
  OcrEngine(const OcrEngine&) = delete;
  OcrEngine& operator=(const OcrEngine&) = delete;
  OcrEngine(OcrEngine&&) = delete;
  OcrEngine& operator=(OcrEngine&&) = delete;
  virtual ~OcrEngine() = default;

  // Finds text regions in a BGR image.
  virtual std::vector<Quad> detect(const cv::Mat& bgr) = 0;

  // Reads the text inside each box; the result keeps the order of `boxes`.
  virtual std::vector<OcrBlock> recognize(const cv::Mat& bgr, const std::vector<Quad>& boxes) = 0;
};

// Text detection and Korean recognition on ONNX Runtime (design.md 5.4, R-3).
class OnnxRuntimeOcrEngine final : public OcrEngine {
 public:
  // Loads both models and the dictionary; throws std::runtime_error if any is unusable.
  explicit OnnxRuntimeOcrEngine(const OcrModelPaths& paths);

  std::vector<Quad> detect(const cv::Mat& bgr) override;
  std::vector<OcrBlock> recognize(const cv::Mat& bgr, const std::vector<Quad>& boxes) override;

 private:
  // Declared first: sessions must be destroyed before the environment.
  Ort::Env env_;
  OnnxModel detector_;
  OnnxModel recognizer_;
  std::vector<std::string> classes_;  // index 0 is the CTC blank
  std::vector<float> input_;          // NCHW tensor buffer reused across runs
};

}  // namespace democue
