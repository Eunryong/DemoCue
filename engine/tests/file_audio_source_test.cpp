#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <numbers>
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "democue/audio_ring.h"
#include "democue/metrics.h"
#include "democue/sources.h"
#include "fake_clock.h"

namespace democue {
namespace {

namespace fs = std::filesystem;
using std::chrono::microseconds;

// The fixture is a 48 kHz WAV, so decoding must resample: 0.5 s of a 1 kHz tone at amplitude 0.5,
// then 0.5 s of silence. Mono, like the narration tracks; a stereo downmix follows FFmpeg's default
// center mix level (as `ffmpeg -ac 1`), which this test does not pin.
constexpr std::uint32_t kWavRate = 48000;
constexpr std::uint16_t kWavChannels = 1;
constexpr std::uint32_t kToneFrames = kWavRate / 2;
constexpr std::uint32_t kWavFrames = kWavRate;
constexpr double kToneHz = 1000;
constexpr double kToneAmplitude = 0.5;
constexpr double kInt16Full = 32767;
constexpr std::size_t kDecodedSamples = 16000;  // 1 s at 16 kHz

fs::path temp_path(const std::string& extension) {
  const auto* info = testing::UnitTest::GetInstance()->current_test_info();
  return fs::temp_directory_path() / (std::string("democue_audio_") + info->name() + extension);
}

void put_tag(std::ofstream& out, std::string_view tag) {
  out.write(tag.data(), static_cast<std::streamsize>(tag.size()));
}

template <typename T>
void put(std::ofstream& out, T value) {
  out.write(reinterpret_cast<const char*>(&value), sizeof value);  // NOLINT: raw little-endian
}

void write_wav(const fs::path& path) {
  constexpr std::uint16_t kBits = 16;
  constexpr std::uint16_t kBitsPerByte = 8;
  constexpr std::uint16_t kBytesPerFrame = kWavChannels * kBits / kBitsPerByte;
  constexpr std::uint32_t kFmtSize = 16;
  constexpr std::uint16_t kPcm = 1;
  constexpr std::uint32_t kHeaderRest = 36;
  const std::uint32_t data_size = kWavFrames * kBytesPerFrame;
  std::ofstream out(path, std::ios::binary);
  put_tag(out, "RIFF");
  put(out, kHeaderRest + data_size);
  put_tag(out, "WAVEfmt ");
  put(out, kFmtSize);
  put(out, kPcm);
  put(out, kWavChannels);
  put(out, kWavRate);
  put(out, kWavRate * kBytesPerFrame);
  put(out, kBytesPerFrame);
  put(out, kBits);
  put_tag(out, "data");
  put(out, data_size);
  for (std::uint32_t i = 0; i < kWavFrames; ++i) {
    const double phase = 2 * std::numbers::pi * kToneHz * i / kWavRate;
    const double value = i < kToneFrames ? kToneAmplitude * std::sin(phase) : 0;
    const auto sample = static_cast<std::int16_t>(std::lround(value * kInt16Full));
    put(out, sample);
  }
}

class TempFile {
 public:
  explicit TempFile(const std::string& extension) : path_(temp_path(extension)) {}
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  TempFile(TempFile&&) = delete;
  TempFile& operator=(TempFile&&) = delete;
  ~TempFile() { fs::remove(path_); }

  [[nodiscard]] const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

double rms(std::span<const float> samples) {
  double sum = 0;
  for (const float s : samples) {
    sum += static_cast<double>(s) * s;
  }
  return std::sqrt(sum / static_cast<double>(samples.size()));
}

struct Played {
  std::vector<float> samples;
  bool closed = false;
};

Played play(const fs::path& file, std::optional<double> speed, test::FakeClock& clock,
            PipelineMetrics& metrics, std::int64_t offset_ms = 0) {
  AudioRing ring(AudioBackpressure::kBlock);
  {
    FileAudioSource source(file, speed, offset_ms);
    source.start(ring, clock, metrics);
  }
  Played out{
      .samples = std::vector<float>(static_cast<std::size_t>(ring.written())),
      .closed = ring.closed(),
  };
  ring.read(0, out.samples);
  return out;
}

TEST(FileAudioSourceTest, DecodesToSixteenKilohertzMono) {
  constexpr std::size_t kTenthSecond = 1600;
  const TempFile wav(".wav");
  write_wav(wav.path());
  const std::vector<float> pcm = decode_audio_file(wav.path());
  ASSERT_EQ(pcm.size(), kDecodedSamples);
  const std::span<const float> all(pcm);
  // A sine of amplitude 0.5 has an RMS of 0.5 / sqrt(2); edges skipped for the resampler filter.
  EXPECT_NEAR(rms(all.subspan(kTenthSecond, 3 * kTenthSecond)),
              kToneAmplitude / std::numbers::sqrt2, 0.01);
  EXPECT_LT(rms(all.subspan(6 * kTenthSecond, 3 * kTenthSecond)), 1e-3);
}

TEST(FileAudioSourceTest, PlaysTheWholeTrackIntoTheRingAndClosesIt) {
  const TempFile wav(".wav");
  write_wav(wav.path());
  test::FakeClock clock;
  PipelineMetrics metrics;
  const Played played = play(wav.path(), std::nullopt, clock, metrics);
  EXPECT_EQ(played.samples, decode_audio_file(wav.path()));
  EXPECT_TRUE(played.closed);
  EXPECT_EQ(metrics.audio_dropped_samples.load(), 0U);
  EXPECT_EQ(metrics.audio_end_ms.load(), 1000);  // the 1 s track
}

TEST(FileAudioSourceTest, EachBlockWaitsUntilItHasPlayed) {
  constexpr std::size_t kBlocks = 50;  // 20 ms blocks in 1 s
  const TempFile wav(".wav");
  write_wav(wav.path());
  test::FakeClock clock;
  PipelineMetrics metrics;
  play(wav.path(), 1.0, clock, metrics);
  ASSERT_EQ(clock.sleeps().size(), kBlocks);
  EXPECT_EQ(clock.sleeps().front(), microseconds(20'000));
  EXPECT_EQ(clock.sleeps().back(), microseconds(1'000'000));
  EXPECT_EQ(latency_stats(metrics.audio_late.counts(), LatencyCounts{}).count, kBlocks);
}

TEST(FileAudioSourceTest, SpeedScalesTheWait) {
  const TempFile wav(".wav");
  write_wav(wav.path());
  test::FakeClock clock;
  PipelineMetrics metrics;
  constexpr double kDoubleSpeed = 2;
  play(wav.path(), kDoubleSpeed, clock, metrics);
  EXPECT_EQ(clock.sleeps().back(), microseconds(500'000));
}

TEST(FileAudioSourceTest, MaxSpeedNeverWaits) {
  const TempFile wav(".wav");
  write_wav(wav.path());
  test::FakeClock clock;
  PipelineMetrics metrics;
  const Played played = play(wav.path(), std::nullopt, clock, metrics);
  EXPECT_TRUE(clock.sleeps().empty());
  EXPECT_EQ(played.samples.size(), kDecodedSamples);
}

TEST(FileAudioSourceTest, OffsetPlacesTheFileOnTheSessionTimeline) {
  constexpr std::int64_t kOffsetMs = 250;
  constexpr std::size_t kOffsetSamples = 4000;  // 250 ms at 16 kHz
  const TempFile wav(".wav");
  write_wav(wav.path());
  const std::vector<float> track = decode_audio_file(wav.path());
  test::FakeClock clock;
  PipelineMetrics metrics;

  const Played late = play(wav.path(), std::nullopt, clock, metrics, kOffsetMs);
  ASSERT_EQ(late.samples.size(), kOffsetSamples + track.size());
  EXPECT_EQ(rms(std::span(late.samples).first(kOffsetSamples)), 0);
  EXPECT_TRUE(std::equal(track.begin(), track.end(), late.samples.begin() + kOffsetSamples));
  EXPECT_EQ(metrics.audio_end_ms.load(), 1000 + kOffsetMs);

  const Played early = play(wav.path(), std::nullopt, clock, metrics, -kOffsetMs);
  EXPECT_TRUE(std::ranges::equal(early.samples, std::span(track).subspan(kOffsetSamples)));
}

TEST(FileAudioSourceTest, TellsVideoFromAudioOnlyFiles) {
  constexpr int kSide = 16;
  constexpr double kFps = 30;
  const TempFile wav(".wav");
  write_wav(wav.path());
  const TempFile avi(".avi");
  {
    cv::VideoWriter writer(avi.path().string(), cv::CAP_OPENCV_MJPEG,
                           cv::VideoWriter::fourcc('M', 'J', 'P', 'G'), kFps,
                           cv::Size(kSide, kSide));
    writer.write(cv::Mat(kSide, kSide, CV_8UC3, cv::Scalar::all(0)));
  }
  EXPECT_FALSE(has_video(wav.path()));
  EXPECT_TRUE(has_video(avi.path()));
  EXPECT_THROW(FileAudioSource(avi.path(), 1.0, 0), std::runtime_error);  // video without audio
}

TEST(FileAudioSourceTest, ThrowsForAFileThatIsNotMedia) {
  const TempFile text(".txt");
  std::ofstream(text.path()) << "not audio";
  EXPECT_THROW(FileAudioSource(text.path(), 1.0, 0), std::runtime_error);
  EXPECT_THROW(has_video(text.path()), std::runtime_error);
}

// A 0.1 s silent 8 kHz FLAC (ffmpeg -f lavfi -i anullsrc=r=8000:cl=mono -t 0.1 -c:a flac
// -frame_size 256, STREAMINFO only) with the second frame's sync byte zeroed. FFmpeg accepts the
// packet and reports the corruption from avcodec_receive_frame, not avcodec_send_packet.
constexpr auto kCorruptFlac = std::to_array<std::uint8_t>({
    0x66, 0x4c, 0x61, 0x43, 0x80, 0x00, 0x00, 0x22, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x0b,
    0x00, 0x00, 0x0c, 0x01, 0xf4, 0x00, 0xf0, 0x00, 0x00, 0x03, 0x20, 0x6a, 0xd0, 0x0f, 0x47,
    0xd8, 0xad, 0x4f, 0x12, 0x00, 0x5b, 0x22, 0xb2, 0xca, 0xa4, 0x8f, 0x78, 0xff, 0xf8, 0x84,
    0x08, 0x00, 0x82, 0x00, 0x00, 0x00, 0xc4, 0x68, 0x00, 0xf8, 0x84, 0x08, 0x01, 0x85, 0x00,
    0x00, 0x00, 0xa8, 0x10, 0xff, 0xf8, 0x84, 0x08, 0x02, 0x8c, 0x00, 0x00, 0x00, 0x1c, 0x98,
    0xff, 0xf8, 0x64, 0x08, 0x03, 0x1f, 0x81, 0x00, 0x00, 0x00, 0x4d, 0x1b,
});

TEST(FileAudioSourceTest, ThrowsWhenTheDecoderRejectsAFrame) {
  const TempFile flac(".flac");
  std::ofstream(flac.path(), std::ios::binary)
      .write(reinterpret_cast<const char*>(kCorruptFlac.data()),  // NOLINT: raw bytes
             kCorruptFlac.size());
  EXPECT_THROW(decode_audio_file(flac.path()), std::runtime_error);
}

}  // namespace
}  // namespace democue
