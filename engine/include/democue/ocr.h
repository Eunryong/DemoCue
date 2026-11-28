#pragma once

#include <array>
#include <filesystem>
#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>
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

struct OcrModelPaths {
  std::filesystem::path detector;    // DBNet ONNX (PaddleOCR det)
  std::filesystem::path recognizer;  // PaddleOCR rec ONNX with a CTC head
  std::filesystem::path dictionary;  // one character per line, in class order
};

// Text detection and Korean recognition on OpenCV dnn (design.md 5.4).
// Concrete type: the ONNX Runtime engine from 5.4 does not exist yet (CONTRIBUTING.md S1).
class OcrEngine {
 public:
  // Loads both models and the dictionary; throws std::runtime_error if any is unusable.
  explicit OcrEngine(const OcrModelPaths& paths);

  // Finds text regions in a BGR image.
  std::vector<Quad> detect(const cv::Mat& bgr);

  // Reads the text inside each box; the result keeps the order of `boxes`.
  std::vector<OcrBlock> recognize(const cv::Mat& bgr, const std::vector<Quad>& boxes);

 private:
  cv::dnn::Net detector_;
  cv::dnn::Net recognizer_;
  std::vector<std::string> classes_;  // index 0 is the CTC blank
};

}  // namespace democue
