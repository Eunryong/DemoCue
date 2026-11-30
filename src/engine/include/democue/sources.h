#pragma once

#include <filesystem>
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>
#include <optional>
#include <stop_token>
#include <thread>
#include <vector>

#include "democue/audio_ring.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/session_clock.h"

namespace democue {

// Plays a video file into a FrameQueue on its own thread (T1, design.md 5.1). Decoding is OpenCV
// videoio on FFmpeg (D-14, docs/decisions/vision-p1.md). Concrete type until LiveVideoSource
// arrives in stage 7 (CONTRIBUTING.md S1).
class FileVideoSource {
 public:
  // Opens `file`. `speed` is the playback rate; nullopt plays as fast as decoding allows
  // (`speed=max`). Throws std::runtime_error if the file has no decodable video.
  FileVideoSource(const std::filesystem::path& file, std::optional<double> speed);

  // Size of the decoded frames.
  [[nodiscard]] cv::Size frame_size() const;

  // Starts T1. Each frame waits until the clock reaches its presentation time divided by the
  // speed; late frames are recorded in metrics.decode_late and never dropped here (design.md 9.3).
  // The queue is closed at the end of the file.
  void start(FrameQueue& queue, SessionClock& clock, PipelineMetrics& metrics);

  // Ends T1 before the next frame, which closes the queue as the end of the file would.
  void stop();

 private:
  void run(const std::stop_token& stop, FrameQueue& queue, SessionClock& clock,
           PipelineMetrics& metrics);

  cv::VideoCapture capture_;
  std::optional<double> speed_;
  // Not the thread's own stop token, so destroying the source still plays the file to its end.
  std::stop_source stop_;
  std::jthread thread_;  // last, so it is joined before capture_ is destroyed
};

// True if `file` has a video stream. Throws std::runtime_error if it is not a readable media file.
bool has_video(const std::filesystem::path& file);

// Decodes the first audio stream of `file` to 16 kHz mono float with libavformat, libavcodec and
// libswresample (D-14). Sample 0 is the first decoded sample. Throws std::runtime_error if the file
// has no decodable audio.
std::vector<float> decode_audio_file(const std::filesystem::path& file);

// Plays the audio track of a media file into an AudioRing on its own thread (T4, design.md 5.2).
// Concrete type until LoopbackAudioSource arrives in stage 7 (CONTRIBUTING.md S1).
class FileAudioSource {
 public:
  // Decodes the whole track of `file` up front, so T4 does no I/O. `speed` as FileVideoSource.
  // `offset_ms` is the session time of the file's first sample (design.md 5.2: a separate TTS file
  // whose 0 s plays at that video time); a negative offset drops the samples before session 0.
  // Throws std::runtime_error if the file has no decodable audio.
  FileAudioSource(const std::filesystem::path& file, std::optional<double> speed,
                  std::int64_t offset_ms);

  // Starts T4. Writes 20 ms blocks; each waits until the clock reaches the end of the block divided
  // by the speed, as a capture device delivers a block once it has been played. Lateness goes to
  // metrics.audio_late, dropped samples to metrics.audio_dropped_samples. Closes the ring at the
  // end.
  void start(AudioRing& ring, SessionClock& clock, PipelineMetrics& metrics);

  // Ends T4 before the next block, which closes the ring as the end of the track would.
  void stop();

 private:
  void run(const std::stop_token& stop, AudioRing& ring, SessionClock& clock,
           PipelineMetrics& metrics);

  std::vector<float> pcm_;
  std::optional<double> speed_;
  std::stop_source stop_;  // as FileVideoSource
  std::jthread thread_;    // last, so it is joined before pcm_ is destroyed
};

}  // namespace democue
