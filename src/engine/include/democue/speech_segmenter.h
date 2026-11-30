#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <variant>

#include "democue/audio_ring.h"

namespace democue {

// Energy VAD (D-13 default: no extra model file) works on 10 ms frames.
inline constexpr std::int64_t kVadFrameSamples = 10 * kSamplesPerMs;
// Frame RMS above this is speech. Measured on the synthetic `say -v Yuna` narration, where it
// separates onsets, offsets and comma pauses (stage 4 grounding).
inline constexpr double kVoicedDbfs = -45;
// Voiced frames in a row that start an utterance, so a click does not (draft).
inline constexpr int kOnsetFrames = 3;
// Silence that ends an utterance (design.md 5.5 silence_ms, draft).
inline constexpr std::int64_t kEndSilenceSamples = 500 * kSamplesPerMs;
// Partial decode cadence while speech goes on (design.md 5.5, draft).
inline constexpr std::int64_t kPartialStepSamples = 500 * kSamplesPerMs;
// Audio kept before the onset so a soft first consonant is inside the decode (draft).
inline constexpr std::int64_t kPrerollSamples = 200 * kSamplesPerMs;
// Longer speech is cut into a forced final, below the 30 s ring and whisper window (design.md 9.2).
inline constexpr std::int64_t kMaxUtteranceSamples = 25'000 * kSamplesPerMs;

// Loudness of one frame, 20 log10(RMS), floored for digital silence.
double frame_dbfs(std::span<const float> frame);

enum class DecodeKind : std::uint8_t { kPartial, kFinal };

// A decode the segmenter asks T5 to run now. All positions are absolute sample indexes.
struct DecodeRequest {
  DecodeKind kind = DecodeKind::kPartial;
  std::int64_t utterance_id = 0;         // partials share the id of their final
  std::int64_t begin_sample = 0;         // decode start, pre-roll included
  std::int64_t end_sample = 0;           // decode end: the end of the frame that triggered it
  std::int64_t speech_begin_sample = 0;  // first voiced frame (Utterance::t_start_ms)
  std::int64_t speech_end_sample = 0;    // final: first silent frame after speech; partial: end
};

// The utterance in speech now.
struct OpenSpeech {
  std::int64_t utterance_id = 0;
  std::int64_t onset_sample = 0;  // first voiced frame
};

// Utterance boundaries and the decode schedule as one pure state machine (design.md 5.5): no
// clock, no ring, no model. T5 feeds it the loudness of each 10 ms frame and runs what it returns.
class SpeechSegmenter {
 public:
  // Takes the frame [frame_begin, frame_begin + kVadFrameSamples). Frames are contiguous except
  // after reset. Returns the decode the frame triggers, if any.
  std::optional<DecodeRequest> push(std::int64_t frame_begin, double dbfs);

  // End of stream at `end_sample`: a final for speech still open.
  std::optional<DecodeRequest> finish(std::int64_t end_sample);

  // T5 skipped the audio before `resume_sample` (design.md 9.3); the open utterance is abandoned.
  void reset(std::int64_t resume_sample);

  // First sample a future request can name; T5 may release everything before it.
  [[nodiscard]] std::int64_t retain_from() const;

  // The utterance in speech after the last frame pushed, if any.
  [[nodiscard]] std::optional<OpenSpeech> speech() const;

 private:
  struct Idle {};
  // Voiced frames in a row since first_sample, fewer than kOnsetFrames so far.
  struct Onset {
    std::int64_t first_sample;
    int voiced_frames;
  };
  // In speech since onset_sample. silence_start is set while a trailing silence grows.
  struct Speaking {
    std::int64_t onset_sample;
    std::int64_t next_partial_sample;
    std::optional<std::int64_t> silence_start;
  };
  using Phase = std::variant<Idle, Onset, Speaking>;

  std::optional<DecodeRequest> speak(Speaking& s, std::int64_t frame_end, bool voiced);
  [[nodiscard]] DecodeRequest request(DecodeKind kind, const Speaking& s, std::int64_t end,
                                      std::int64_t speech_end) const;
  [[nodiscard]] std::int64_t decode_begin(std::int64_t onset) const;

  Phase phase_ = Idle{};
  std::int64_t position_ = 0;  // end of the last frame pushed
  std::int64_t floor_ = 0;     // nothing before it can be decoded: start or last skip
  std::int64_t utterance_id_ = 0;
};

}  // namespace democue
