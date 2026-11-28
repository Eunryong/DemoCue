#include <atomic>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>
#include <optional>
#include <stdexcept>
#include <thread>

#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/session_clock.h"
#include "democue/sources.h"

namespace democue {

namespace {

constexpr double kMicrosPerMilli = 1000;

void wait_for_due_time(double due_ms, SessionClock& clock, LatencyHistogram& late) {
  const SessionTime due(std::llround(due_ms * kMicrosPerMilli));
  if (clock.now() < due) {
    clock.sleep_until(due);
  }
  late.record(clock.now() - due);
}

}  // namespace

FileVideoSource::FileVideoSource(const std::filesystem::path& file, std::optional<double> speed)
    : capture_(file.string(), cv::CAP_FFMPEG), speed_(speed) {
  assert(!speed || *speed > 0);
  if (!capture_.isOpened() || frame_size().empty()) {
    throw std::runtime_error("cannot decode video " + file.string());
  }
}

cv::Size FileVideoSource::frame_size() const {
  return {static_cast<int>(capture_.get(cv::CAP_PROP_FRAME_WIDTH)),
          static_cast<int>(capture_.get(cv::CAP_PROP_FRAME_HEIGHT))};
}

void FileVideoSource::start(FrameQueue& queue, SessionClock& clock, PipelineMetrics& metrics) {
  thread_ = std::jthread([this, &queue, &clock, &metrics] { run(queue, clock, metrics); });
}

void FileVideoSource::run(FrameQueue& queue, SessionClock& clock, PipelineMetrics& metrics) {
  Frame frame;
  std::optional<double> first_pts_ms;
  while (capture_.read(frame.bgr)) {
    const double pts_ms = capture_.get(cv::CAP_PROP_POS_MSEC);
    // Files may start at a nonzero timestamp; the session timeline starts at the first frame.
    first_pts_ms = first_pts_ms.value_or(pts_ms);
    const double media_ms = pts_ms - *first_pts_ms;
    frame.t_ms = std::llround(media_ms);
    if (speed_) {
      wait_for_due_time(media_ms / *speed_, clock, metrics.decode_late);
    }
    metrics.frames_in.fetch_add(1, std::memory_order_relaxed);
    if (queue.push(frame)) {
      metrics.frames_dropped_queue_full.fetch_add(1, std::memory_order_relaxed);
    }
  }
  queue.close();
}

}  // namespace democue
