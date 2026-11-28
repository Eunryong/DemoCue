#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "democue/speech.h"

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

// whisper.cpp on the GPU (Metal on macOS, D-4): Korean, greedy, token timestamps, no prompt and no
// carried-over context, so the script never biases what is heard (D-6 option A).
class WhisperModel {
 public:
  // Loads the ggml model and decodes 1 s of silence once, because the first decode after loading
  // costs about 630 ms more (stage 4 grounding). Throws std::runtime_error if loading fails.
  explicit WhisperModel(const std::filesystem::path& model);

  // Transcribes 16 kHz mono `pcm` whose first sample plays at `origin_ms`. Throws
  // std::runtime_error if whisper fails.
  std::vector<Word> transcribe(std::span<const float> pcm, std::int64_t origin_ms);

 private:
  struct Free {
    void operator()(whisper_context* ctx) const;
  };
  std::unique_ptr<whisper_context, Free> ctx_;
  std::vector<float> padded_;  // short input copied and padded with silence
  std::vector<RawToken> tokens_;
};

}  // namespace democue
