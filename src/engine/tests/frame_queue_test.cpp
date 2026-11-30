#include "democue/frame_queue.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <opencv2/core.hpp>
#include <thread>
#include <vector>

namespace democue {
namespace {

constexpr int kWidth = 4;
constexpr int kHeight = 2;

// Frames are told apart by t_ms.
Frame make_frame(std::int64_t t_ms) {
  return {.t_ms = t_ms, .bgr = cv::Mat(kHeight, kWidth, CV_8UC3, cv::Scalar::all(0))};
}

std::vector<std::int64_t> drain(FrameQueue& queue) {
  queue.close();
  std::vector<std::int64_t> seqs;
  Frame out;
  while (queue.pop(out)) {
    seqs.push_back(out.t_ms);
  }
  return seqs;
}

TEST(FrameQueueTest, PopsInPushOrder) {
  FrameQueue queue(3, Backpressure::kDropOldest, cv::Size(kWidth, kHeight));
  for (std::int64_t seq = 0; seq < 3; ++seq) {
    Frame f = make_frame(seq);
    EXPECT_FALSE(queue.push(f));
  }
  EXPECT_EQ(queue.size(), 3U);
  EXPECT_EQ(drain(queue), (std::vector<std::int64_t>{0, 1, 2}));
}

TEST(FrameQueueTest, DropOldestKeepsTheNewestFramesWhenFull) {
  FrameQueue queue(2, Backpressure::kDropOldest, cv::Size(kWidth, kHeight));
  std::vector<bool> dropped;
  for (std::int64_t seq = 0; seq < 4; ++seq) {
    Frame f = make_frame(seq);
    dropped.push_back(queue.push(f));
  }
  EXPECT_EQ(dropped, (std::vector<bool>{false, false, true, true}));
  EXPECT_EQ(drain(queue), (std::vector<std::int64_t>{2, 3}));
}

TEST(FrameQueueTest, PushHandsBackAPreallocatedBufferOfTheFrameSize) {
  FrameQueue queue(2, Backpressure::kDropOldest, cv::Size(kWidth, kHeight));
  Frame f = make_frame(0);
  const uchar* pushed = f.bgr.data;
  ASSERT_FALSE(queue.push(f));
  EXPECT_EQ(f.bgr.size(), cv::Size(kWidth, kHeight));
  EXPECT_NE(f.bgr.data, pushed);
}

TEST(FrameQueueTest, PopReturnsFalseOnceClosedAndDrained) {
  constexpr std::int64_t kSeq = 7;
  FrameQueue queue(2, Backpressure::kBlock, cv::Size(kWidth, kHeight));
  Frame f = make_frame(kSeq);
  ASSERT_FALSE(queue.push(f));
  queue.close();
  Frame out;
  ASSERT_TRUE(queue.pop(out));
  EXPECT_EQ(out.t_ms, kSeq);
  EXPECT_FALSE(queue.pop(out));
}

TEST(FrameQueueTest, BlockPolicyLosesNoFrameWhenTheConsumerIsSlower) {
  constexpr std::int64_t kFrames = 200;
  FrameQueue queue(2, Backpressure::kBlock, cv::Size(kWidth, kHeight));
  std::thread producer([&] {
    for (std::int64_t seq = 0; seq < kFrames; ++seq) {
      Frame f = make_frame(seq);
      EXPECT_FALSE(queue.push(f));
    }
    queue.close();
  });
  std::vector<std::int64_t> seqs;
  Frame out;
  while (queue.pop(out)) {
    seqs.push_back(out.t_ms);
  }
  producer.join();
  std::vector<std::int64_t> expected(kFrames);
  for (std::int64_t seq = 0; seq < kFrames; ++seq) {
    expected.at(static_cast<std::size_t>(seq)) = seq;
  }
  EXPECT_EQ(seqs, expected);
}

// T2 closes the queue as it ends; a failed T2 must not leave T1 waiting on a full queue.
TEST(FrameQueueTest, ABlockedPushReturnsOnceTheConsumerClosesTheQueue) {
  FrameQueue queue(1, Backpressure::kBlock, cv::Size(kWidth, kHeight));
  Frame first = make_frame(0);
  ASSERT_FALSE(queue.push(first));
  std::jthread producer([&] {
    Frame second = make_frame(1);
    EXPECT_TRUE(queue.push(second));
  });
  queue.close();
  producer.join();
  EXPECT_EQ(drain(queue), std::vector<std::int64_t>{0});
}

}  // namespace
}  // namespace democue
