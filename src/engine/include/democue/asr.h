#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "democue/audio_ring.h"
#include "democue/metrics.h"
#include "democue/morphs.h"
#include "democue/session_clock.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/speech_segmenter.h"

struct whisper_context;  // whisper.h stays out of public headers

namespace democue {

// One decoded whisper token. Tokens are byte-level BPE, so `bytes` may hold part of a UTF-8
// syllable. Times are whisper's 10 ms units from the start of the decoded audio.
struct RawToken {
  std::string bytes;
  std::int64_t t0_cs = 0;
  std::int64_t t1_cs = 0;
  float prob = 0;
};

// Builds words from tokens: a token whose bytes begin with a space starts a word, and bytes are
// joined before any UTF-8 decoding. A word spans its first token's t0 to its last token's t1,
// shifted by `origin_ms`; its prob is the token mean. A trailing incomplete UTF-8 sequence is cut.
std::vector<Word> group_words(std::span<const RawToken> tokens, std::int64_t origin_ms);

// whisper.cpp on the GPU (Metal on macOS, D-4): one fixed language, greedy, token timestamps, no
// prompt and no carried-over context, so the script never biases what is heard (D-6 option A).
class WhisperModel {
 public:
  // Loads the ggml model and decodes 1 s of silence once, because the first decode after loading
  // costs about 630 ms more (stage 4 grounding). `language` is whisper's code ("ko", "en"); a fixed
  // one, because detection per utterance could take a Korean demo's English terms for English.
  // Throws std::runtime_error if loading fails.
  WhisperModel(const std::filesystem::path& model, std::string language);

  // Transcribes 16 kHz mono `pcm` whose first sample plays at `origin_ms`. Throws
  // std::runtime_error if whisper fails.
  std::vector<Word> transcribe(std::span<const float> pcm, std::int64_t origin_ms);

 private:
  struct Free {
    void operator()(whisper_context* ctx) const;
  };
  std::unique_ptr<whisper_context, Free> ctx_;
  std::string language_;
  std::vector<float> padded_;  // short input copied and padded with silence
  std::vector<RawToken> tokens_;
};

// Transcribes 16 kHz mono audio whose first sample plays at the given ms: WhisperModel in
// production, a fake in tests (the model is the mock boundary, CONTRIBUTING.md 5).
using Transcribe = std::function<std::vector<Word>(std::span<const float>, std::int64_t)>;

struct AsrOptions {
  // Playback rate of the source; nullopt (speed=max) decodes finals only, never skips audio and
  // logs no latency (design.md 9.7).
  std::optional<double> speed;
  std::vector<NarrationIntent> intents;  // the script, compared with each final (design.md 5.6)
  std::optional<TagMorphs> tag_morphs;   // fills each final's Word::morphs (D-7)
};

// T5 (design.md 4.1, 5.5, 5.6): reads the ring in 10 ms frames, runs the SpeechSegmenter and the
// decodes it asks for, logs every speech edge and every partial and final utterance, and after
// each final logs comparison 1 for every intent whose window holds it.
class AsrWorker {
 public:
  AsrWorker(AudioRing& ring, SessionLog& log, PipelineMetrics& metrics, Transcribe transcribe,
            AsrOptions options);
  AsrWorker(const AsrWorker&) = delete;
  AsrWorker& operator=(const AsrWorker&) = delete;
  AsrWorker(AsrWorker&&) = delete;
  AsrWorker& operator=(AsrWorker&&) = delete;
  ~AsrWorker() = default;

  // Processes every complete frame now in the ring, running decodes inline. Returns false once
  // the ring is closed and drained, after the final of any speech still open.
  bool drain(const SessionClock& clock);

  // Drains every 10 ms until the end of the stream.
  void run(SessionClock& clock);

 private:
  void announce_speech(const std::optional<DecodeRequest>& request);
  void handle(const DecodeRequest& request, const SessionClock& clock);
  void decode(const DecodeRequest& request, const SessionClock& clock);
  void skip_backlog(std::int64_t live_edge);
  [[nodiscard]] std::optional<std::int64_t> latency_ms(std::int64_t speech_end_sample,
                                                       SessionTime now) const;

  AudioRing& ring_;
  SessionLog& log_;
  PipelineMetrics& metrics_;
  Transcribe transcribe_;
  std::optional<double> speed_;
  std::vector<NarrationIntent> intents_;
  std::optional<TagMorphs> tag_morphs_;
  std::vector<Utterance>
      finals_;  // with intents only: every final so far, for intents that span several
  SpeechSegmenter segmenter_;
  std::optional<std::int64_t> announced_;  // the utterance in speech as last logged
  std::int64_t position_ = 0;              // next sample to read
  bool degraded_ = false;                  // audio was skipped; set on the next utterance
  std::array<float, kVadFrameSamples> frame_{};
  std::vector<float> decode_buffer_;  // reserved for the longest request once
};

}  // namespace democue
