#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/dnn/shape_utils.hpp>
#include <opencv2/imgproc.hpp>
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

// Recognition input follows rec_image_shape 3,48,W and resize_norm_img
// (tools/infer/predict_rec.py): keep aspect ratio at height 48, pad right with zeros, squash only
// crops wider than the input. The width is fixed because OpenCV dnn 4.14 runs these models only
// with a static input shape; 960 = 48 x 20 fits 99% of the crops detected on the stage 1 frames
// (docs/decisions/ocr-validation.md).
constexpr int kRecHeight = 48;
constexpr int kRecWidth = 960;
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

cv::dnn::Net load_net(const std::filesystem::path& path) {
  if (!std::filesystem::is_regular_file(path)) {
    throw std::runtime_error("model file not found: " + path.string());
  }
  return cv::dnn::readNetFromONNX(path.string());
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

cv::Mat rec_blob(const cv::Mat& crop) {
  const double aspect = static_cast<double>(crop.cols) / crop.rows;
  const int width = std::min(kRecWidth, static_cast<int>(std::ceil(kRecHeight * aspect)));
  cv::Mat resized;
  cv::resize(crop, resized, cv::Size{width, kRecHeight});
  const cv::Mat padded = cv::Mat::zeros(kRecHeight, kRecWidth, CV_32FC3);
  resized.convertTo(padded(cv::Rect{0, 0, width, kRecHeight}), CV_32FC3, kRecScale, kRecShift);
  return cv::dnn::blobFromImage(padded);
}

// Greedy CTC over a [1, T, classes] softmax output (PaddleOCR CTCLabelDecode).
OcrBlock ctc_decode(const cv::Mat& probs, const std::vector<std::string>& classes) {
  assert(probs.total() % classes.size() == 0);
  const cv::Mat steps = probs.reshape(1, static_cast<int>(probs.total() / classes.size()));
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

OcrEngine::OcrEngine(const OcrModelPaths& paths)
    : detector_(load_net(paths.detector)),
      recognizer_(load_net(paths.recognizer)),
      classes_(load_dictionary(paths.dictionary)) {
  // A dictionary that does not match the model's class count would decode garbage silently.
  recognizer_.setInput(rec_blob(cv::Mat::zeros(kRecHeight, kRecWidth, CV_8UC3)));
  const cv::dnn::MatShape out = cv::dnn::shape(recognizer_.forward());
  if (out.size() != 3 || std::cmp_not_equal(out.back(), classes_.size())) {
    throw std::runtime_error("recognizer output does not match dictionary " +
                             paths.dictionary.string() + " (" + std::to_string(classes_.size()) +
                             " classes expected)");
  }
}

std::vector<Quad> OcrEngine::detect(const cv::Mat& bgr) {
  const cv::Size input{round_to_stride(bgr.cols), round_to_stride(bgr.rows)};
  const cv::Scalar mean{kDetMean.at(0) * kPixelMax, kDetMean.at(1) * kPixelMax,
                        kDetMean.at(2) * kPixelMax};
  const cv::Scalar scale{1.0 / (kDetStd.at(0) * kPixelMax), 1.0 / (kDetStd.at(1) * kPixelMax),
                         1.0 / (kDetStd.at(2) * kPixelMax)};
  detector_.setInput(cv::dnn::blobFromImageWithParams(
      bgr, cv::dnn::Image2BlobParams{scale, input, mean, /*swapRB=*/false}));
  const cv::Mat out = detector_.forward();
  // PaddleOCR det outputs a [1, 1, H, W] probability map.
  assert(std::cmp_equal(out.total(), input.area()));
  return db_boxes(out.reshape(1, input.height), bgr.size());
}

std::vector<OcrBlock> OcrEngine::recognize(const cv::Mat& bgr, const std::vector<Quad>& boxes) {
  std::vector<OcrBlock> blocks;
  blocks.reserve(boxes.size());
  for (const auto& box : boxes) {
    recognizer_.setInput(rec_blob(crop_quad(bgr, box)));
    OcrBlock block = ctc_decode(recognizer_.forward(), classes_);
    block.box = box;
    blocks.push_back(std::move(block));
  }
  return blocks;
}

}  // namespace democue
