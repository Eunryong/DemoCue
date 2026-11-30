#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace democue {

// whisper.cpp input format: 16 kHz mono float (design.md 5.2).
inline constexpr std::int64_t kSampleRate = 16000;
inline constexpr std::int64_t kSamplesPerMs = kSampleRate / 1000;
// 30 s, whisper's input window and the final re-decode range (design.md 9.2).
inline constexpr std::size_t kAudioRingSamples = 30 * kSampleRate;

// Session time of a sample index. Sample 0 is the first sample of the stream, so the index is the
// audio clock and no block carries its own timestamp.
constexpr std::int64_t sample_to_ms(std::int64_t sample) { return sample / kSamplesPerMs; }

// What write does when the samples do not fit (design.md 9.7 `backpressure = drop | block`).
enum class AudioBackpressure : std::uint8_t {
  kDrop,   // real time: the writer never waits; the block is dropped and later replaced by silence
  kBlock,  // offline: the writer waits until the reader releases room
};

// Single-producer single-consumer ring of 16 kHz mono samples between T4 and T5 (design.md 4.5).
// Positions are absolute sample indexes. The reader keeps samples until it releases them, so the
// ring is also the utterance buffer for the final decode. Nothing is allocated after construction.
class AudioRing {
 public:
  // Preallocates kAudioRingSamples samples.
  explicit AudioRing(AudioBackpressure policy);

  // T4. Appends `samples`. Returns true if they were dropped (kDrop only). Dropped samples are
  // owed as silence ahead of the next block that fits, so an index always matches its play time.
  bool write(std::span<const float> samples);

  // T4. Ends the stream after the last write.
  void close();

  // T5. Index one past the last written sample.
  [[nodiscard]] std::int64_t written() const;

  // T5. True once close() was called; read it before written() to know written() is final.
  [[nodiscard]] bool closed() const;

  // T5. Copies the samples [from, from + out.size()), which must be written and not released.
  void read(std::int64_t from, std::span<float> out) const;

  // T5. Gives the samples before `upto` back to the writer; never moves backwards.
  void release(std::int64_t upto);

  // T5, as it ends: from now on write drops what does not fit instead of waiting, so T4 cannot
  // wait on a reader that has stopped.
  void stop_reading();

 private:
  [[nodiscard]] std::size_t room() const;
  void store(std::span<const float> samples);
  void store_silence(std::size_t count);

  const AudioBackpressure policy_;
  std::vector<float> samples_;
  // Next index to write; stored only by T4, so T5 may read samples_ below it.
  std::atomic<std::int64_t> written_{0};
  // First index T5 still needs; stored only by T5, so T4 may overwrite samples_ below it.
  std::atomic<std::int64_t> released_{0};
  // Set by T4 after its last write.
  std::atomic<bool> closed_{false};
  // Set by T5 as it ends.
  std::atomic<bool> reader_stopped_{false};
  std::size_t owed_silence_ = 0;  // T4 only
};

}  // namespace democue
