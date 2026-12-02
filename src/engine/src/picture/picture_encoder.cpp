#include <onnxruntime_c_api.h>
#include <onnxruntime_cxx_api.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "democue/picture.h"

namespace democue {

namespace {

// PE-Core-B-16 at 224 px: 14 x 14 patches of 16 px, inputs scaled to [-1, 1] (open_clip's
// PE-Core preprocessing: Resize 224 x 224, Normalize mean 0.5, std 0.5).
constexpr int kSide = 224;
constexpr int kGrid = 14;
constexpr double kScale = 2.0 / 255.0;
constexpr double kShift = -1.0;

Ort::Session load_session(const Ort::Env& env, const std::filesystem::path& path) {
  if (!std::filesystem::is_regular_file(path)) {
    throw std::runtime_error("model file not found: " + path.string());
  }
  try {
    Ort::Session session(env, path.c_str(), Ort::SessionOptions{});
    if (session.GetInputCount() != 1 || session.GetOutputCount() != 2) {
      throw std::runtime_error("expected one input and two outputs");
    }
    // A model exported with other classes would silently shift every class name.
    const std::vector<std::int64_t> scores =
        session.GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
    if (scores != std::vector<std::int64_t>{kPictureClassCount}) {
      throw std::runtime_error("expected one score per picture class");
    }
    return session;
  } catch (const std::exception& e) {
    throw std::runtime_error("cannot load model " + path.string() + ": " + e.what());
  }
}

// The patch's box in the source image; the model saw it squashed to a square.
cv::Rect patch_box(std::int64_t patch, cv::Size image) {
  const auto row = static_cast<int>(patch / kGrid);
  const auto col = static_cast<int>(patch % kGrid);
  const int x0 = col * image.width / kGrid;
  const int y0 = row * image.height / kGrid;
  return {x0, y0, ((col + 1) * image.width / kGrid) - x0, ((row + 1) * image.height / kGrid) - y0};
}

}  // namespace

OnnxRuntimePictureEncoder::OnnxRuntimePictureEncoder(const std::filesystem::path& model)
    : session_(load_session(env_, model)) {}

PictureScores OnnxRuntimePictureEncoder::score(const cv::Mat& bgr) {
  cv::Mat rgb;
  cv::resize(bgr, rgb, {kSide, kSide}, 0, 0, cv::INTER_LINEAR);
  cv::cvtColor(rgb, rgb, cv::COLOR_BGR2RGB);
  rgb.convertTo(rgb, CV_32FC3, kScale, kShift);
  constexpr auto kPlane = static_cast<std::size_t>(kSide) * kSide;
  input_.resize(3 * kPlane);
  std::array<cv::Mat, 3> planes;
  for (std::size_t c = 0; c < planes.size(); ++c) {
    planes.at(c) = cv::Mat(kSide, kSide, CV_32F, std::span(input_).subspan(c * kPlane).data());
  }
  cv::split(rgb, planes.data());

  const std::array<std::int64_t, 4> shape{1, 3, kSide, kSide};
  const auto memory = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);
  const Ort::Value tensor = Ort::Value::CreateTensor<float>(memory, input_.data(), input_.size(),
                                                            shape.data(), shape.size());
  const std::array<const char*, 1> inputs{"image"};
  const std::array<const char*, 2> outputs{"scores", "patch"};
  std::vector<Ort::Value> out = session_.Run(Ort::RunOptions{nullptr}, inputs.data(), &tensor, 1,
                                             outputs.data(), outputs.size());
  const std::span scores(out.at(0).GetTensorData<float>(), kPictureClassCount);
  const std::span patches(out.at(1).GetTensorData<std::int64_t>(), kPictureClassCount);
  PictureScores result;
  for (std::size_t c = 0; c < kPictureClassCount; ++c) {
    result.at(c) = {
        .score = scores.subspan(c).front(),
        .box = patch_box(patches.subspan(c).front(), bgr.size()),
    };
  }
  return result;
}

}  // namespace democue
