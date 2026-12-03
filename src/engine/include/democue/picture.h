#pragma once

#include <onnxruntime_cxx_api.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <opencv2/core.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace democue {

// Picture classes the narration can name without screen text, in the picture model's output order
// (scripts/export_picture_model.py).
inline constexpr std::array<std::string_view, 4> kPictureClasses{
    "character",
    "map",
    "image",
    "chart",
};
inline constexpr std::size_t kPictureClassCount = kPictureClasses.size();

// How much a keyframe shows one picture class: the best patch's similarity to the class prompts
// and that patch's box in keyframe pixels.
struct PictureScore {
  float score = 0;
  cv::Rect box;
};

using PictureScores = std::array<PictureScore, kPictureClassCount>;

// Picture scoring of a keyframe (docs/decisions/picture-encoder.md). Abstract so tests can fake
// model inference (CONTRIBUTING.md 5), like OcrEngine.
class PictureEncoder {
 public:
  PictureEncoder() = default;
  PictureEncoder(const PictureEncoder&) = delete;
  PictureEncoder& operator=(const PictureEncoder&) = delete;
  PictureEncoder(PictureEncoder&&) = delete;
  PictureEncoder& operator=(PictureEncoder&&) = delete;
  virtual ~PictureEncoder() = default;

  // Scores every class in a BGR image.
  virtual PictureScores score(const cv::Mat& bgr) = 0;
};

// The exported PE-Core-B-16 picture model on ONNX Runtime.
class OnnxRuntimePictureEncoder final : public PictureEncoder {
 public:
  // Loads the model; throws std::runtime_error if it is unusable.
  explicit OnnxRuntimePictureEncoder(const std::filesystem::path& model);

  PictureScores score(const cv::Mat& bgr) override;

 private:
  // Declared first: the session must be destroyed before the environment.
  Ort::Env env_;
  Ort::Session session_;
  std::vector<float> input_;  // NCHW tensor buffer reused across runs
};

}  // namespace democue
