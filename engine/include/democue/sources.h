#pragma once

#include <filesystem>
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>
#include <optional>
#include <thread>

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

 private:
  void run(FrameQueue& queue, SessionClock& clock, PipelineMetrics& metrics);

  cv::VideoCapture capture_;
  std::optional<double> speed_;
  std::jthread thread_;  // last, so it is joined before capture_ is destroyed
};

}  // namespace democue
