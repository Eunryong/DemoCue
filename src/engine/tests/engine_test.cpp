#include "democue/engine.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numbers>
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>
#include <optional>
#include <semaphore>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "democue/asr.h"
#include "democue/compare/snapshot.h"
#include "democue/ocr.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/state_store.h"
#include "democue_test/fake_picture.h"
#include "log_files.h"
#include "wav_file.h"

namespace democue {
namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

// Long enough never to pass in a passing test.
constexpr milliseconds kNever{30'000};

constexpr int kScenes = 3;
constexpr int kFramesPerScene = 20;  // 0.67 s at 30 fps: past the 300 ms stability time
constexpr double kFps = 30;
constexpr int kWidth = 64;
constexpr int kHeight = 48;
constexpr double kGrayStep = 80;  // every pixel changes by more than change_pixel_delta: a cut

double scene_gray(int scene) { return (scene + 1) * kGrayStep; }

// Three still gray screens, each a cut from the one before, as an MJPEG clip. The last one lasts
// `last_frames`.
fs::path write_video(const fs::path& path, int last_frames = kFramesPerScene) {
  cv::VideoWriter writer(path.string(), cv::CAP_OPENCV_MJPEG,
                         cv::VideoWriter::fourcc('M', 'J', 'P', 'G'), kFps,
                         cv::Size(kWidth, kHeight));
  for (int scene = 0; scene < kScenes; ++scene) {
    for (int i = 0; i < (scene + 1 == kScenes ? last_frames : kFramesPerScene); ++i) {
      writer.write(cv::Mat(kHeight, kWidth, CV_8UC3, cv::Scalar::all(scene_gray(scene))));
    }
  }
  return path;
}

// 300 ms of silence, 1 s of a tone the VAD hears as speech, then silence up to `seconds`.
fs::path write_narration(const fs::path& path, std::uint32_t seconds = 2) {
  constexpr std::uint32_t kRate = 16000;
  constexpr std::uint32_t kSpeechBegin = kRate * 3 / 10;
  constexpr std::uint32_t kSpeechEnd = kSpeechBegin + kRate;
  const std::uint32_t kTotal = kRate * seconds;
  constexpr double kToneHz = 440;
  constexpr double kAmplitude = 8000;
  std::vector<std::int16_t> samples(kTotal);
  for (std::uint32_t i = kSpeechBegin; i < kSpeechEnd; ++i) {
    samples.at(i) = static_cast<std::int16_t>(
        std::lround(kAmplitude * std::sin(2 * std::numbers::pi * kToneHz * i / kRate)));
  }
  test::write_wav(path, kRate, samples);
  return path;
}

// Session time that moves only when a thread sleeps on it; several engine threads share it.
class SteppingClock final : public SessionClock {
 public:
  [[nodiscard]] SessionTime now() const override { return SessionTime(us_.load()); }
  void sleep_until(SessionTime t) override {
    std::int64_t now = us_.load();
    while (now < t.count() && !us_.compare_exchange_weak(now, t.count())) {
    }
    std::this_thread::yield();
  }

 private:
  std::atomic<std::int64_t> us_{0};
};

// The model boundary: one block per keyframe, named after the keyframe's gray level.
class FakeOcr : public OcrEngine {
 public:
  std::vector<Quad> detect(const cv::Mat& /*bgr*/) override {
    const Quad box{cv::Point2f{1, 2}, cv::Point2f{30, 2}, cv::Point2f{30, 12}, cv::Point2f{1, 12}};
    return {box};
  }
  std::vector<OcrBlock> recognize(const cv::Mat& bgr, const std::vector<Quad>& boxes) override {
    const auto gray = static_cast<int>(std::lround(cv::mean(bgr)(0) / kGrayStep));
    return {{.text = "screen " + std::to_string(gray), .confidence = 1, .box = boxes.at(0)}};
  }
};

class ThrowingOcr final : public FakeOcr {
 public:
  std::vector<OcrBlock> recognize(const cv::Mat& /*bgr*/,
                                  const std::vector<Quad>& /*boxes*/) override {
    throw std::runtime_error("ocr failed");
  }
};

// Holds the first recognition until released, so a stop cannot drain.
class GatedOcr final : public FakeOcr {
 public:
  std::vector<OcrBlock> recognize(const cv::Mat& bgr, const std::vector<Quad>& boxes) override {
    entered_.release();
    gate_.acquire();
    gate_.release();
    return FakeOcr::recognize(bgr, boxes);
  }
  void wait_until_entered() { entered_.acquire(); }
  void open() { gate_.release(); }

 private:
  std::counting_semaphore<> entered_{0};
  std::binary_semaphore gate_{0};
};

Transcribe fake_transcribe() {
  return [](std::span<const float> /*pcm*/, std::int64_t origin_ms) {
    constexpr std::int64_t kWordMs = 100;
    constexpr float kProb = 0.9F;
    return std::vector<Word>{
        {
            .text = "말",
            .t_start_ms = origin_ms,
            .t_end_ms = origin_ms + kWordMs,
            .prob = kProb,
            .morphs = {},
        },
    };
  };
}

Transcribe failing_transcribe() {
  return [](std::span<const float> /*pcm*/, std::int64_t /*origin_ms*/) -> std::vector<Word> {
    throw std::runtime_error("asr failed");
  };
}

StoreState state_of(const Engine& engine) {
  return engine.store().read([](const StoreState& s) { return s; });
}

fs::path created(const fs::path& dir) {
  fs::create_directories(dir);
  return dir;
}

// The inputs and the log directory live in one temp directory, removed with it. The config plays
// both inputs at speed=max.
class EngineTest : public testing::Test {
 protected:
  test::TempDir dir_;
  fs::path log_dir_ = created(dir_.path()) / "log";
  EngineConfig config_{
      .video = write_video(dir_.path() / "video.avi"),
      .audio = write_narration(dir_.path() / "narration.wav"),
      .audio_offset_ms = 0,
      .speed = std::nullopt,
      .log_dir = log_dir_,
      .intents = {},
  };
  SteppingClock clock_;
};

std::vector<std::string> ocr_texts(const StoreState& s) {
  std::vector<std::string> out;
  for (const LiveScene& scene : s.scenes) {
    if (const auto* ocr = std::get_if<compare::OcrResult>(&scene.ocr)) {
      for (const compare::ScreenBlock& block : ocr->blocks) {
        out.push_back(block.text);
      }
    }
  }
  return out;
}

StoreState wait_until_closed(const Engine& engine) {
  const auto deadline = steady_clock::now() + kNever;
  StoreState s = state_of(engine);
  while (!s.closed && steady_clock::now() < deadline) {
    engine.store().wait_change(s.version, deadline);
    s = state_of(engine);
  }
  return s;
}

TEST_F(EngineTest, ScenesOcrAndSpeechReachTheStore) {
  Engine engine(config_, {
                             .ocr = std::make_unique<FakeOcr>(),
                             .picture = std::make_unique<test::FakePictureEncoder>(),
                             .transcribe = fake_transcribe(),
                             .tag_morphs = std::nullopt,
                         });
  engine.start(clock_);
  engine.wait_input_end();
  engine.stop(milliseconds{0});

  const StoreState s = state_of(engine);
  EXPECT_EQ(s.scenes.size(), static_cast<std::size_t>(kScenes));
  EXPECT_EQ(ocr_texts(s), (std::vector<std::string>{"screen 1", "screen 2", "screen 3"}));
  ASSERT_EQ(s.finals.size(), 1U);
  EXPECT_EQ(s.finals.at(0).text, "말");
  EXPECT_FALSE(s.speech.speaking);
  EXPECT_TRUE(s.closed);
  EXPECT_FALSE(s.engine_error.has_value());
}

// The file ends 100 ms into the last screen, before it could be stable; it is OCR'd all the same.
TEST_F(EngineTest, TheLastScreenIsReadEvenWhenTheInputEndsBeforeItIsStable) {
  constexpr int kShortLast = 3;
  config_.video = write_video(dir_.path() / "short_end.avi", kShortLast);
  Engine engine(config_, {
                             .ocr = std::make_unique<FakeOcr>(),
                             .picture = std::make_unique<test::FakePictureEncoder>(),
                             .transcribe = std::nullopt,
                             .tag_morphs = std::nullopt,
                         });
  engine.start(clock_);
  engine.wait_input_end();
  engine.stop(milliseconds{0});
  EXPECT_EQ(ocr_texts(state_of(engine)),
            (std::vector<std::string>{"screen 1", "screen 2", "screen 3"}));
}

TEST_F(EngineTest, StopAfterTheInputEndsWritesTheSummary) {
  Engine engine(config_, {
                             .ocr = std::make_unique<FakeOcr>(),
                             .picture = std::make_unique<test::FakePictureEncoder>(),
                             .transcribe = fake_transcribe(),
                             .tag_morphs = std::nullopt,
                         });
  engine.start(clock_);
  engine.wait_input_end();
  const SessionSummary summary = engine.stop(milliseconds{0});

  EXPECT_TRUE(summary.report_ready);
  EXPECT_EQ(summary.counts.frames_processed, static_cast<std::uint64_t>(kScenes) * kFramesPerScene);
  EXPECT_EQ(summary.counts.utterances_final, 1U);
  const cv::FileStorage written = test::parse(test::read_file(log_dir_ / "summary.json"));
  EXPECT_EQ(static_cast<int>(written["counts"]["frames_processed"]), kScenes * kFramesPerScene);
  EXPECT_TRUE(written["speed"].isNone());  // speed=max; dev bench reads it to convert media time
  EXPECT_EQ(test::read_lines(log_dir_ / "scenes.jsonl").size(),
            static_cast<std::size_t>(3 * kScenes));  // start, stable, ocr per scene
}

TEST_F(EngineTest, StopEndsTheInputsAndDrainsWhatWasRead) {
  config_.speed = 1.0;
  Engine engine(config_, {
                             .ocr = std::make_unique<FakeOcr>(),
                             .picture = std::make_unique<test::FakePictureEncoder>(),
                             .transcribe = std::nullopt,
                             .tag_morphs = std::nullopt,
                         });
  engine.start(clock_);
  const SessionSummary summary = engine.stop(kNever);
  EXPECT_TRUE(summary.report_ready);
  EXPECT_EQ(summary.counts.frames_processed + summary.counts.frames_dropped,
            summary.counts.frames_in);
  const cv::FileStorage written = test::parse(test::read_file(log_dir_ / "summary.json"));
  EXPECT_EQ(static_cast<double>(written["speed"]), 1.0);
  EXPECT_TRUE(state_of(engine).closed);
}

TEST_F(EngineTest, AStopThatCannotDrainReportsTheCountsSoFarAndALaterStopFinishes) {
  auto gated = std::make_unique<GatedOcr>();
  GatedOcr& ocr = *gated;
  Engine engine(config_, {
                             .ocr = std::move(gated),
                             .picture = std::make_unique<test::FakePictureEncoder>(),
                             .transcribe = std::nullopt,
                             .tag_morphs = std::nullopt,
                         });
  engine.start(clock_);
  ocr.wait_until_entered();
  EXPECT_FALSE(engine.stop(milliseconds{0}).report_ready);
  EXPECT_FALSE(fs::exists(log_dir_ / "summary.json"));
  ocr.open();
  EXPECT_TRUE(engine.stop(kNever).report_ready);
  EXPECT_TRUE(fs::exists(log_dir_ / "summary.json"));
}

TEST_F(EngineTest, AFailingOcrClosesTheStoreWithItsErrorAndStopRethrowsIt) {
  Engine engine(config_, {
                             .ocr = std::make_unique<ThrowingOcr>(),
                             .picture = std::make_unique<test::FakePictureEncoder>(),
                             .transcribe = std::nullopt,
                             .tag_morphs = std::nullopt,
                         });
  engine.start(clock_);
  EXPECT_EQ(wait_until_closed(engine).engine_error, "ocr failed");
  EXPECT_THROW(engine.stop(kNever), std::runtime_error);
  EXPECT_FALSE(fs::exists(log_dir_ / "summary.json"));
}

// At speed=max T4 waits for room in the ring; once T5 has failed, nothing would give it any.
TEST_F(EngineTest, AFailingTranscriberAtSpeedMaxStopsWithItsErrorInsteadOfHanging) {
  constexpr std::uint32_t kLongerThanTheRing = 40;
  config_.audio = write_narration(dir_.path() / "long.wav", kLongerThanTheRing);
  auto engine =
      std::make_unique<Engine>(config_, Engines{
                                            .ocr = std::make_unique<FakeOcr>(),
                                            .picture = std::make_unique<test::FakePictureEncoder>(),
                                            .transcribe = failing_transcribe(),
                                            .tag_morphs = std::nullopt,
                                        });
  engine->start(clock_);
  EXPECT_EQ(wait_until_closed(*engine).engine_error, "asr failed");
  EXPECT_THROW(engine->stop(kNever), std::runtime_error);
  engine.reset();  // joins T4
  EXPECT_FALSE(fs::exists(log_dir_ / "summary.json"));
}

TEST_F(EngineTest, AMissingInputIsASourceError) {
  config_.video = dir_.path() / "missing.mp4";
  try {
    const Engine engine(config_, {
                                     .ocr = std::make_unique<FakeOcr>(),
                                     .picture = std::make_unique<test::FakePictureEncoder>(),
                                     .transcribe = std::nullopt,
                                     .tag_morphs = std::nullopt,
                                 });
    FAIL() << "the engine opened a missing file";
  } catch (const EngineError& e) {
    EXPECT_EQ(e.kind(), EngineError::Kind::kSourceUnavailable);
  }
}

class BrokenModel final : public FakeOcr {
 public:
  std::vector<Quad> detect(const cv::Mat& /*bgr*/) override {
    throw std::runtime_error("cannot run the detector");
  }
};

TEST_F(EngineTest, AModelThatFailsItsWarmUpIsAModelError) {
  try {
    const Engine engine(config_, {
                                     .ocr = std::make_unique<BrokenModel>(),
                                     .picture = std::make_unique<test::FakePictureEncoder>(),
                                     .transcribe = std::nullopt,
                                     .tag_morphs = std::nullopt,
                                 });
    FAIL() << "the warm-up did not run the detector";
  } catch (const EngineError& e) {
    EXPECT_EQ(e.kind(), EngineError::Kind::kModelLoadFailed);
  }
}

// OpenCV throws cv::Exception, which is not a std::runtime_error; it used to escape as an
// ENGINE_ERROR instead of a model error.
class OpenCvBrokenModel final : public FakeOcr {
 public:
  std::vector<Quad> detect(const cv::Mat& bgr) override {
    cv::Mat wrong;
    cv::add(bgr, cv::Mat::zeros(1, 1, CV_8UC3), wrong);  // sizes differ: throws cv::Exception
    return {};
  }
};

TEST_F(EngineTest, AnOpenCvErrorInTheWarmUpIsAModelError) {
  try {
    const Engine engine(config_, {
                                     .ocr = std::make_unique<OpenCvBrokenModel>(),
                                     .picture = std::make_unique<test::FakePictureEncoder>(),
                                     .transcribe = std::nullopt,
                                     .tag_morphs = std::nullopt,
                                 });
    FAIL() << "the warm-up did not run the detector";
  } catch (const EngineError& e) {
    EXPECT_EQ(e.kind(), EngineError::Kind::kModelLoadFailed);
  }
}

}  // namespace
}  // namespace democue
