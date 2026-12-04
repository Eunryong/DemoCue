#include "fake_engines.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <numbers>
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "democue/engine.h"
#include "democue/ocr.h"
#include "democue/speech.h"
#include "democue_test/fake_picture.h"
#include "democue_test/kiwi_morphs.h"
#include "models.h"
#include "wav_file.h"

namespace democue::daemon::fakes {

namespace {

constexpr int kWidth = 320;
constexpr int kHeight = 240;
constexpr double kFps = 30;
constexpr float kLineHeight = 30;
constexpr float kBlockWidth = 200;
constexpr float kMargin = 10;

std::size_t nearest_screen(const cv::Scalar& mean) {
  std::size_t best = 0;
  double best_distance = std::numeric_limits<double>::max();
  for (std::size_t i = 0; i < kFakeScreens.size(); ++i) {
    const double distance = cv::norm(kFakeScreens.at(i).bgr - mean);
    if (distance < best_distance) {
      best = i;
      best_distance = distance;
    }
  }
  return best;
}

class FakeOcr final : public OcrEngine {
 public:
  std::vector<Quad> detect(const cv::Mat& bgr) override {
    std::vector<Quad> boxes;
    const auto& screen = kFakeScreens.at(nearest_screen(cv::mean(bgr)));
    for (std::size_t line = 0; line < screen.texts.size(); ++line) {
      const float top = kMargin + (static_cast<float>(line) * (kLineHeight + kMargin));
      const float bottom = top + kLineHeight;
      const float right = kMargin + kBlockWidth;
      boxes.push_back(Quad{
          cv::Point2f{kMargin, top},
          cv::Point2f{right, top},
          cv::Point2f{right, bottom},
          cv::Point2f{kMargin, bottom},
      });
    }
    return boxes;
  }
  std::vector<OcrBlock> recognize(const cv::Mat& bgr, const std::vector<Quad>& boxes) override {
    constexpr float kConfidence = 0.9F;
    const auto& screen = kFakeScreens.at(nearest_screen(cv::mean(bgr)));
    std::vector<OcrBlock> blocks;
    for (std::size_t i = 0; i < boxes.size() && i < screen.texts.size(); ++i) {
      blocks.push_back({
          .text = std::string(screen.texts.at(i)),
          .confidence = kConfidence,
          .box = boxes.at(i),
      });
    }
    return blocks;
  }
};

}  // namespace

// NOLINTNEXTLINE(bugprone-throwing-static-initialization): a bad_alloc here ends the test
const std::array<FakeScreen, 3> kFakeScreens{{
    {.bgr = cv::Scalar(30, 30, 230), .texts = {"주행 요약", "급가속 2회"}},
    {.bgr = cv::Scalar(100, 250, 100), .texts = {"도착했어요"}},
    {.bgr = cv::Scalar(160, 20, 20), .texts = {"출발", "점수 90점"}},
}};  // NOLINT(readability-trailing-comma): the outer braces are std::array's own aggregate

Engines fake_engines() {
  return {
      .ocr = std::make_unique<FakeOcr>(),
      .picture = std::make_unique<test::FakePictureEncoder>(),
      .transcribe =
          [](std::span<const float> /*pcm*/, std::int64_t origin_ms) {
            constexpr std::int64_t kWordMs = 300;
            constexpr float kProb = 0.9F;
            return std::vector<Word>{
                {
                    .text = "도착",
                    .t_start_ms = origin_ms,
                    .t_end_ms = origin_ms + kWordMs,
                    .prob = kProb,
                    .morphs = {},
                },
            };
          },
      .tag_morphs =
          [](std::span<Word> words) {
            for (Word& w : words) {
              w.morphs = democue::test::kiwi_morphs(w.text);
            }
          },
  };
}

Engines load_fake_engines(const ModelFiles& files, const std::string& /*language*/) {
  if (std::filesystem::exists(files.dir / kFailLoadMarker)) {
    throw std::runtime_error("the fake model in " + files.dir.string() + " is marked broken");
  }
  return fake_engines();
}

void write_screens_video(const std::filesystem::path& path, double seconds_per_screen) {
  cv::VideoWriter writer(path.string(), cv::CAP_OPENCV_MJPEG,
                         cv::VideoWriter::fourcc('M', 'J', 'P', 'G'), kFps,
                         cv::Size(kWidth, kHeight));
  const auto frames = static_cast<int>(std::lround(seconds_per_screen * kFps));
  for (const FakeScreen& screen : kFakeScreens) {
    for (int i = 0; i < frames; ++i) {
      writer.write(cv::Mat(kHeight, kWidth, CV_8UC3, screen.bgr));
    }
  }
}

// Two 1 s bursts of a 440 Hz tone, each after 500 ms of silence.
void write_tone_bursts(const std::filesystem::path& path) {
  constexpr std::uint32_t kRate = 16000;
  constexpr std::uint32_t kSilence = kRate / 2;
  constexpr std::uint32_t kBurst = kRate;
  constexpr int kBursts = 2;
  constexpr double kToneHz = 440;
  constexpr double kAmplitude = 8000;
  std::vector<std::int16_t> samples(((kSilence + kBurst) * kBursts) + kSilence);
  for (int b = 0; b < kBursts; ++b) {
    const std::uint32_t begin = kSilence + (static_cast<std::uint32_t>(b) * (kSilence + kBurst));
    for (std::uint32_t i = begin; i < begin + kBurst; ++i) {
      samples.at(i) = static_cast<std::int16_t>(
          std::lround(kAmplitude * std::sin(2 * std::numbers::pi * kToneHz * i / kRate)));
    }
  }
  democue::test::write_wav(path, kRate, samples);
}

}  // namespace democue::daemon::fakes
