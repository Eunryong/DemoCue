#include "democue/audio_ring.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>

namespace democue {

AudioRing::AudioRing(AudioBackpressure policy) : policy_(policy), samples_(kAudioRingSamples) {}

std::size_t AudioRing::room() const {
  const std::int64_t used =
      written_.load(std::memory_order_relaxed) - released_.load(std::memory_order_acquire);
  return samples_.size() - static_cast<std::size_t>(used);
}

void AudioRing::store(std::span<const float> samples) {
  const std::int64_t at = written_.load(std::memory_order_relaxed);
  const auto offset = static_cast<std::size_t>(at) % samples_.size();
  const std::size_t first = std::min(samples.size(), samples_.size() - offset);
  std::ranges::copy(samples.first(first), samples_.begin() + static_cast<std::ptrdiff_t>(offset));
  std::ranges::copy(samples.subspan(first), samples_.begin());
  written_.store(at + static_cast<std::int64_t>(samples.size()), std::memory_order_release);
}

void AudioRing::store_silence(std::size_t count) {
  const std::int64_t at = written_.load(std::memory_order_relaxed);
  const auto offset = static_cast<std::size_t>(at) % samples_.size();
  const std::size_t first = std::min(count, samples_.size() - offset);
  const auto begin = samples_.begin() + static_cast<std::ptrdiff_t>(offset);
  std::fill(begin, begin + static_cast<std::ptrdiff_t>(first), 0.0F);
  std::fill(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(count - first), 0.0F);
  written_.store(at + static_cast<std::int64_t>(count), std::memory_order_release);
}

bool AudioRing::write(std::span<const float> samples) {
  assert(samples.size() <= samples_.size());
  if (policy_ == AudioBackpressure::kBlock) {
    for (std::int64_t seen = released_.load(std::memory_order_acquire);
         room() < samples.size() && !reader_stopped_.load();
         seen = released_.load(std::memory_order_acquire)) {
      released_.wait(seen, std::memory_order_acquire);
    }
    if (room() < samples.size()) {
      return true;  // T5 has stopped on an error, which its caller reports
    }
  } else {
    const std::size_t silence = std::min(owed_silence_, room());
    store_silence(silence);
    owed_silence_ -= silence;
    if (owed_silence_ > 0 || room() < samples.size()) {
      owed_silence_ += samples.size();
      return true;
    }
  }
  store(samples);
  return false;
}

void AudioRing::stop_reading() {
  reader_stopped_.store(true);
  // A writer waits only while samples are unreleased, so this moves released_ and wakes it.
  release(written());
}

void AudioRing::close() { closed_.store(true, std::memory_order_release); }

std::int64_t AudioRing::written() const { return written_.load(std::memory_order_acquire); }

bool AudioRing::closed() const { return closed_.load(std::memory_order_acquire); }

void AudioRing::read(std::int64_t from, std::span<float> out) const {
  assert(from >= released_.load(std::memory_order_relaxed));
  assert(from + static_cast<std::int64_t>(out.size()) <= written());
  const auto offset = static_cast<std::size_t>(from) % samples_.size();
  const std::size_t first = std::min(out.size(), samples_.size() - offset);
  const auto begin = samples_.begin() + static_cast<std::ptrdiff_t>(offset);
  std::ranges::copy(begin, begin + static_cast<std::ptrdiff_t>(first), out.begin());
  std::ranges::copy(samples_.begin(),
                    samples_.begin() + static_cast<std::ptrdiff_t>(out.size() - first),
                    out.begin() + static_cast<std::ptrdiff_t>(first));
}

void AudioRing::release(std::int64_t upto) {
  if (upto <= released_.load(std::memory_order_relaxed)) {
    return;
  }
  assert(upto <= written());
  released_.store(upto, std::memory_order_release);
  released_.notify_one();
}

}  // namespace democue
