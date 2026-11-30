#include "democue/audio_ring.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <numeric>
#include <thread>
#include <vector>

namespace democue {
namespace {

constexpr auto kCapacity = static_cast<std::int64_t>(kAudioRingSamples);

std::vector<float> ramp(std::size_t n, float start) {
  std::vector<float> out(n);
  std::iota(out.begin(), out.end(), start);
  return out;
}

std::vector<float> read(const AudioRing& ring, std::int64_t from, std::size_t n) {
  std::vector<float> out(n);
  ring.read(from, out);
  return out;
}

TEST(AudioRingTest, ReadsBackWhatWasWrittenAcrossTheWrapPoint) {
  constexpr std::size_t kTail = 300;
  constexpr std::int64_t kKeep = 200;
  AudioRing ring(AudioBackpressure::kDrop);
  ASSERT_FALSE(ring.write(std::vector<float>(kAudioRingSamples - kKeep)));
  ring.release(kCapacity - kKeep);
  const std::vector<float> block = ramp(kTail, 1);
  ASSERT_FALSE(ring.write(block));
  EXPECT_EQ(ring.written(), kCapacity - kKeep + static_cast<std::int64_t>(kTail));
  EXPECT_EQ(read(ring, kCapacity - kKeep, kTail), block);
}

TEST(AudioRingTest, DropPolicyDropsWhatDoesNotFitAndRepaysItAsSilence) {
  constexpr std::size_t kBlock = 320;
  AudioRing ring(AudioBackpressure::kDrop);
  ASSERT_FALSE(ring.write(std::vector<float>(kAudioRingSamples, 1)));
  const std::vector<float> lost = ramp(kBlock, 1);
  EXPECT_TRUE(ring.write(lost));
  EXPECT_EQ(ring.written(), kCapacity);

  ring.release(2 * kBlock);
  const std::vector<float> next = ramp(kBlock, 1000);
  EXPECT_FALSE(ring.write(next));
  // The dropped block's slot holds silence, so `next` keeps the index of its play time.
  EXPECT_EQ(ring.written(), kCapacity + (2 * kBlock));
  EXPECT_EQ(read(ring, kCapacity, kBlock), std::vector<float>(kBlock, 0));
  EXPECT_EQ(read(ring, kCapacity + kBlock, kBlock), next);
}

TEST(AudioRingTest, BlockPolicyWaitsForTheReaderInsteadOfDropping) {
  constexpr std::size_t kExtra = 160;
  AudioRing ring(AudioBackpressure::kBlock);
  const std::vector<float> extra = ramp(kExtra, 7);
  std::jthread writer([&] {
    ring.write(std::vector<float>(kAudioRingSamples));
    EXPECT_FALSE(ring.write(extra));
  });
  while (ring.written() < kCapacity) {
    std::this_thread::yield();
  }
  ring.release(kExtra);
  writer.join();
  EXPECT_EQ(ring.written(), kCapacity + static_cast<std::int64_t>(kExtra));
  EXPECT_EQ(read(ring, kCapacity, kExtra), extra);
}

TEST(AudioRingTest, ReleaseNeverMovesBackwards) {
  constexpr std::int64_t kReleased = 1000;
  AudioRing ring(AudioBackpressure::kDrop);
  ASSERT_FALSE(ring.write(std::vector<float>(kAudioRingSamples)));
  ring.release(kReleased);
  ring.release(kReleased / 2);
  EXPECT_FALSE(ring.write(std::vector<float>(kReleased)));
}

TEST(AudioRingTest, CloseEndsTheStream) {
  AudioRing ring(AudioBackpressure::kDrop);
  EXPECT_FALSE(ring.closed());
  ring.close();
  EXPECT_TRUE(ring.closed());
}

// A failed T5 must not leave T4 waiting for room it will never release.
TEST(AudioRingTest, ABlockedWriteDropsOnceTheReaderStops) {
  AudioRing ring(AudioBackpressure::kBlock);
  std::jthread writer([&] {
    ring.write(std::vector<float>(kAudioRingSamples));
    // Waits until the reader stops; then at most the room its last release gave still fits.
    bool dropped = false;
    for (int i = 0; i < 3 && !dropped; ++i) {
      dropped = ring.write(std::vector<float>(kAudioRingSamples));
    }
    EXPECT_TRUE(dropped);
  });
  while (ring.written() < kCapacity) {
    std::this_thread::yield();
  }
  ring.stop_reading();
  writer.join();
}

}  // namespace
}  // namespace democue
