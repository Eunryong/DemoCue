#include "democue/frame_queue.h"

#include <cassert>
#include <cstddef>
#include <mutex>
#include <opencv2/core.hpp>
#include <utility>

namespace democue {

FrameQueue::FrameQueue(std::size_t capacity, Backpressure policy, cv::Size frame_size)
    : policy_(policy), slots_(capacity) {
  assert(capacity > 0);
  for (Frame& slot : slots_) {
    slot.bgr.create(frame_size, CV_8UC3);
  }
}

bool FrameQueue::push(Frame& frame) {
  std::unique_lock lock(mutex_);
  bool dropped = false;
  if (policy_ == Backpressure::kBlock) {
    not_full_.wait(lock, [&] { return count_ < slots_.size() || closed_; });
    if (closed_) {
      return true;  // T2 has stopped on an error, which its caller reports
    }
  } else if (count_ == slots_.size()) {
    head_ = (head_ + 1) % slots_.size();
    --count_;
    dropped = true;
  }
  std::swap(slots_.at((head_ + count_) % slots_.size()), frame);
  ++count_;
  lock.unlock();
  not_empty_.notify_one();
  return dropped;
}

bool FrameQueue::pop(Frame& frame) {
  std::unique_lock lock(mutex_);
  not_empty_.wait(lock, [&] { return count_ > 0 || closed_; });
  if (count_ == 0) {
    return false;
  }
  std::swap(slots_.at(head_), frame);
  head_ = (head_ + 1) % slots_.size();
  --count_;
  lock.unlock();
  not_full_.notify_one();
  return true;
}

void FrameQueue::close() {
  {
    const std::scoped_lock lock(mutex_);
    closed_ = true;
  }
  not_empty_.notify_all();
  not_full_.notify_all();
}

std::size_t FrameQueue::size() const {
  const std::scoped_lock lock(mutex_);
  return count_;
}

}  // namespace democue
