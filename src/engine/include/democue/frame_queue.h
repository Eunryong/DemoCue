#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <opencv2/core.hpp>
#include <vector>

namespace democue {

// T1 to T2 queue length, about 267 ms at 30 fps (design.md 9.2).
inline constexpr std::size_t kFrameQueueCapacity = 8;

struct Frame {
  std::int64_t t_ms = 0;  // presentation time on the session timeline (design.md 2)
  cv::Mat bgr;
};

// What push does when the queue is full (design.md 9.7 `backpressure = drop | block`).
enum class Backpressure : std::uint8_t {
  kDropOldest,  // real time: the newest frames matter most (design.md 9.3)
  kBlock,       // offline: every frame is processed
};

// Fixed-capacity FIFO from T1 to T2 (design.md 4.5, 9.2). Frames are swapped in and out instead of
// copied, so the preallocated image buffers circulate and nothing is allocated per frame.
class FrameQueue {
 public:
  // Preallocates `capacity` BGR buffers of `frame_size`.
  FrameQueue(std::size_t capacity, Backpressure policy, cv::Size frame_size);

  // Takes `frame` and leaves a spare buffer in it. Returns true if the oldest frame was dropped to
  // make room; under kBlock it waits for room instead and drops only `frame`, once closed.
  bool push(Frame& frame);

  // Waits for the oldest frame and swaps it into `frame`. Returns false once closed and empty.
  bool pop(Frame& frame);

  // Ends the stream; pop still returns the frames already queued. The consumer closes it too as it
  // ends, so a producer under kBlock cannot wait on a consumer that has stopped.
  void close();

  // Number of queued frames.
  [[nodiscard]] std::size_t size() const;

 private:
  const Backpressure policy_;
  // Guards slots_, head_, count_ and closed_.
  mutable std::mutex mutex_;
  std::condition_variable not_empty_;
  std::condition_variable not_full_;
  std::vector<Frame> slots_;  // ring; queued frames are slots_[head_ .. head_ + count_)
  std::size_t head_ = 0;
  std::size_t count_ = 0;
  bool closed_ = false;
};

}  // namespace democue
