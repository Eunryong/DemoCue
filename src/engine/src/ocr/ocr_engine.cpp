#include <onnxruntime_c_api.h>
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "democue/ocr.h"

namespace democue {

namespace {

// Detection constants follow the PP-OCRv5 mobile det pipeline in PaddleOCR 3.x
// (paddleocr/_pipelines/ocr.py defaults, ppocr/data/imaug/operators.py NormalizeImage).
// Mean and std are per channel of the BGR image as read, so channel order is not swapped.
constexpr double kPixelMax = 255.0;
constexpr std::array<double, 3> kDetMean{0.485, 0.456, 0.406};
constexpr std::array<double, 3> kDetStd{0.229, 0.224, 0.225};
// DetResizeForTest rounds each side to this stride; limit_type=min with limit_side_len=64
// means a 720p frame is never downscaled.
constexpr int kDetStride = 32;
// DBPostProcess (ppocr/postprocess/db_postprocess.py): thresh, box_thresh, unclip_ratio,
// max_candidates, min_size.
constexpr float kDetBinaryThreshold = 0.3F;
constexpr double kDetBoxThreshold = 0.6;
constexpr float kDetUnclipRatio = 1.5F;
constexpr std::size_t kDetMaxCandidates = 1000;
constexpr float kDetMinSide = 3.0F;
// After unclipping, DBPostProcess requires min_size + 2.
constexpr float kDetMinSideUnclipped = kDetMinSide + 2.0F;

// Recognition input follows rec_image_shape 3,48,320 and resize_norm_img
// (tools/infer/predict_rec.py): keep aspect ratio at height 48 and pad right with zeros to at
// least 320 wide; wider crops get a wider input instead of being squashed.
constexpr int kRecHeight = 48;
constexpr int kRecMinWidth = 320;
// resize_norm_img maps pixels to [-1, 1]: (x / 255 - 0.5) / 0.5 = x / 127.5 - 1.
constexpr double kRecScale = 2.0 / kPixelMax;
constexpr double kRecShift = -1.0;
// get_rotate_crop_image (tools/infer/utility.py) treats crops this tall as vertical text.
constexpr float kVerticalAspect = 1.5F;

int round_to_stride(int side) {
  return std::max(kDetStride, ((side + (kDetStride / 2)) / kDetStride) * kDetStride);
}

std::vector<std::string> load_dictionary(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) {
    throw std::runtime_error("cannot open dictionary " + path.string());
  }
  // PaddleOCR CTCLabelDecode: blank first, dictionary lines, then a space (use_space_char).
  std::vector<std::string> classes{""};
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    classes.push_back(line);
  }
  classes.emplace_back(" ");
  return classes;
}

OnnxModel load_model(const Ort::Env& env, const std::filesystem::path& path) {
  if (!std::filesystem::is_regular_file(path)) {
    throw std::runtime_error("model file not found: " + path.string());
  }
  try {
    Ort::Session session(env, path.c_str(), Ort::SessionOptions{});
    if (session.GetInputCount() != 1 || session.GetOutputCount() != 1) {
      throw std::runtime_error("expected one input and one output");
    }
    const Ort::AllocatorWithDefaultOptions allocator;
    std::string input = session.GetInputNameAllocated(0, allocator).get();
    std::string output = session.GetOutputNameAllocated(0, allocator).get();
    return {.session = std::move(session), .input = std::move(input), .output = std::move(output)};
  } catch (const std::exception& e) {
    throw std::runtime_error("cannot load model " + path.string() + ": " + e.what());
  }
}

// Writes an HxWx3 float image into `out` as a 1x3xHxW tensor and returns its shape.
std::array<std::int64_t, 4> to_nchw(const cv::Mat& image, std::vector<float>& out) {
  assert(image.type() == CV_32FC3 && image.isContinuous());
  const auto plane = static_cast<std::size_t>(image.rows) * static_cast<std::size_t>(image.cols);
  out.resize(3 * plane);
  std::array<cv::Mat, 3> planes;
  for (std::size_t c = 0; c < planes.size(); ++c) {
    planes.at(c) = cv::Mat(image.size(), CV_32F, std::span(out).subspan(c * plane).data());
  }
  cv::split(image, planes.data());
  return {1, 3, image.rows, image.cols};
}

Ort::Value run(OnnxModel& model, std::vector<float>& input, std::array<std::int64_t, 4> shape) {
  const auto memory = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);
  const Ort::Value tensor = Ort::Value::CreateTensor<float>(memory, input.data(), input.size(),
                                                            shape.data(), shape.size());
  const char* input_name = model.input.c_str();
  const char* output_name = model.output.c_str();
  std::vector<Ort::Value> out =
      model.session.Run(Ort::RunOptions{nullptr}, &input_name, &tensor, 1, &output_name, 1);
  return std::move(out.front());
}

// Views the last two dimensions of a float output tensor as a single-channel matrix.
cv::Mat as_matrix(Ort::Value& tensor) {
  const std::vector<std::int64_t> shape = tensor.GetTensorTypeAndShapeInfo().GetShape();
  assert(shape.size() >= 2);
  return {static_cast<int>(shape.at(shape.size() - 2)), static_cast<int>(shape.back()), CV_32F,
          tensor.GetTensorMutableData<float>()};
}

// get_mini_boxes order: of the two leftmost corners the upper one is top-left.
Quad order_corners(std::array<cv::Point2f, 4> p) {
  std::ranges::sort(p, {}, &cv::Point2f::x);
  const auto by_y = [](const cv::Point2f& a, const cv::Point2f& b) { return a.y < b.y; };
  const auto [tl, bl] = std::minmax(p.at(0), p.at(1), by_y);
  const auto [tr, br] = std::minmax(p.at(2), p.at(3), by_y);
  return {tl, tr, br, bl};
}

// box_score_fast: mean probability inside the box polygon.
double box_score(const cv::Mat& prob, const cv::RotatedRect& rect) {
  std::array<cv::Point2f, 4> corners{};
  rect.points(corners.data());
  const cv::Rect bounds = rect.boundingRect() & cv::Rect{0, 0, prob.cols, prob.rows};
  assert(!bounds.empty());
  std::array<cv::Point, 4> polygon{};
  std::ranges::transform(corners, polygon.begin(), [&](const cv::Point2f& c) {
    return cv::Point{cvRound(c.x) - bounds.x, cvRound(c.y) - bounds.y};
  });
  cv::Mat mask = cv::Mat::zeros(bounds.size(), CV_8U);
  cv::fillConvexPoly(mask, polygon.data(), static_cast<int>(polygon.size()), cv::Scalar{1});
  return cv::mean(prob(bounds), mask).val[0];
}

// The unclip offset distance is area * unclip_ratio / perimeter; offsetting a rectangle by d
// with round joins has a minimum-area rectangle 2d larger on each axis.
cv::RotatedRect unclip(const cv::RotatedRect& rect) {
  const float w = rect.size.width;
  const float h = rect.size.height;
  const float d = w * h * kDetUnclipRatio / (2.0F * (w + h));
  return {rect.center, cv::Size2f{w + (2 * d), h + (2 * d)}, rect.angle};
}

// DBPostProcess with box_type=quad, score_mode=fast, mapped back to image coordinates.
std::vector<Quad> db_boxes(const cv::Mat& prob, cv::Size image) {
  cv::Mat bitmap;
  cv::compare(prob, kDetBinaryThreshold, bitmap, cv::CMP_GT);
  std::vector<std::vector<cv::Point>> contours;
  cv::findContours(bitmap, contours, cv::RETR_LIST, cv::CHAIN_APPROX_SIMPLE);
  contours.resize(std::min(contours.size(), kDetMaxCandidates));

  const float sx = static_cast<float>(image.width) / static_cast<float>(prob.cols);
  const float sy = static_cast<float>(image.height) / static_cast<float>(prob.rows);
  std::vector<Quad> boxes;
  for (const auto& contour : contours) {
    const cv::RotatedRect rect = cv::minAreaRect(contour);
    if (std::min(rect.size.width, rect.size.height) < kDetMinSide ||
        box_score(prob, rect) < kDetBoxThreshold) {
      continue;
    }
    const cv::RotatedRect grown = unclip(rect);
    if (std::min(grown.size.width, grown.size.height) < kDetMinSideUnclipped) {
      continue;
    }
    std::array<cv::Point2f, 4> corners{};
    grown.points(corners.data());
    for (auto& c : corners) {
      c.x = std::clamp(std::round(c.x * sx), 0.0F, static_cast<float>(image.width));
      c.y = std::clamp(std::round(c.y * sy), 0.0F, static_cast<float>(image.height));
    }
    boxes.push_back(order_corners(corners));
  }
  return boxes;
}

cv::Mat crop_quad(const cv::Mat& bgr, const Quad& q) {
  const auto [tl, tr, br, bl] = q;
  const auto width = static_cast<float>(std::max(cv::norm(tr - tl), cv::norm(br - bl)));
  const auto height = static_cast<float>(std::max(cv::norm(bl - tl), cv::norm(br - tr)));
  const std::array<cv::Point2f, 4> dst{
      cv::Point2f{0, 0},
      cv::Point2f{width, 0},
      cv::Point2f{width, height},
      cv::Point2f{0, height},
  };
  cv::Mat crop;
  cv::warpPerspective(bgr, crop, cv::getPerspectiveTransform(q.data(), dst.data()),
                      cv::Size{std::max(1, cvRound(width)), std::max(1, cvRound(height))},
                      cv::INTER_CUBIC, cv::BORDER_REPLICATE);
  if (static_cast<float>(crop.rows) >= static_cast<float>(crop.cols) * kVerticalAspect) {
    cv::rotate(crop, crop, cv::ROTATE_90_COUNTERCLOCKWISE);
  }
  return crop;
}

cv::Mat rec_image(const cv::Mat& crop) {
  const double aspect = static_cast<double>(crop.cols) / crop.rows;
  const auto width = static_cast<int>(std::ceil(kRecHeight * aspect));
  cv::Mat resized;
  cv::resize(crop, resized, cv::Size{width, kRecHeight});
  cv::Mat padded = cv::Mat::zeros(kRecHeight, std::max(kRecMinWidth, width), CV_32FC3);
  resized.convertTo(padded(cv::Rect{0, 0, width, kRecHeight}), CV_32FC3, kRecScale, kRecShift);
  return padded;
}

// Greedy CTC over a T x classes softmax output (PaddleOCR CTCLabelDecode).
OcrBlock ctc_decode(const cv::Mat& steps, const std::vector<std::string>& classes) {
  assert(std::cmp_equal(steps.cols, classes.size()));
  OcrBlock block{.text = {}, .confidence = 0.0F, .box = {}};
  double prob_sum = 0.0;
  int emitted = 0;
  int previous = 0;
  for (int t = 0; t < steps.rows; ++t) {
    double best_prob = 0.0;
    cv::Point best;
    cv::minMaxLoc(steps.row(t), nullptr, &best_prob, nullptr, &best);
    if (best.x != 0 && best.x != previous) {
      block.text += classes.at(static_cast<std::size_t>(best.x));
      prob_sum += best_prob;
      ++emitted;
    }
    previous = best.x;
  }
  if (emitted > 0) {
    block.confidence = static_cast<float>(prob_sum / emitted);
  }
  return block;
}

}  // namespace

OnnxRuntimeOcrEngine::OnnxRuntimeOcrEngine(const OcrModelPaths& paths)
    : env_(ORT_LOGGING_LEVEL_WARNING, "democue"),
      detector_(load_model(env_, paths.detector)),
      recognizer_(load_model(env_, paths.recognizer)),
      classes_(load_dictionary(paths.dictionary)) {
  // A dictionary that does not match the model's class count would decode garbage silently.
  const cv::Mat blank = rec_image(cv::Mat::zeros(kRecHeight, kRecMinWidth, CV_8UC3));
  Ort::Value out = run(recognizer_, input_, to_nchw(blank, input_));
  if (std::cmp_not_equal(as_matrix(out).cols, classes_.size())) {
    throw std::runtime_error("recognizer output does not match dictionary " +
                             paths.dictionary.string() + " (" + std::to_string(classes_.size()) +
                             " classes expected)");
  }
}

std::vector<Quad> OnnxRuntimeOcrEngine::detect(const cv::Mat& bgr) {
  const cv::Size input{round_to_stride(bgr.cols), round_to_stride(bgr.rows)};
  cv::Mat image;
  cv::resize(bgr, image, input);
  image.convertTo(image, CV_32FC3, 1.0 / kPixelMax);
  cv::subtract(image, cv::Scalar{kDetMean.at(0), kDetMean.at(1), kDetMean.at(2)}, image);
  cv::divide(image, cv::Scalar{kDetStd.at(0), kDetStd.at(1), kDetStd.at(2)}, image);
  Ort::Value out = run(detector_, input_, to_nchw(image, input_));
  // PaddleOCR det outputs a [1, 1, H, W] probability map.
  const cv::Mat prob = as_matrix(out);
  assert(prob.size() == input);
  return db_boxes(prob, bgr.size());
}

std::vector<OcrBlock> OnnxRuntimeOcrEngine::recognize(const cv::Mat& bgr,
                                                      const std::vector<Quad>& boxes) {
  std::vector<OcrBlock> blocks;
  blocks.reserve(boxes.size());
  for (const auto& box : boxes) {
    Ort::Value out = run(recognizer_, input_, to_nchw(rec_image(crop_quad(bgr, box)), input_));
    OcrBlock block = ctc_decode(as_matrix(out), classes_);
    block.box = box;
    blocks.push_back(std::move(block));
  }
  return blocks;
}

}  // namespace democue
