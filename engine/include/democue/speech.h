#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace democue {

struct Word {
  std::string text;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
  float prob = 0;
};

struct FinalInfo {  // present only on finals (status is derived, design 6.4)
  std::optional<std::int64_t>
      asr_latency_ms;  // session time when final was ready - speech end; nullopt at speed=max
  std::int64_t decode_ms = 0;
};

struct Utterance {
  std::int64_t utterance_id = 0;
  std::int64_t t_start_ms = 0;  // VAD onset (first voiced frame)
  std::int64_t t_end_ms = 0;    // final: energy silence start (first silent frame after last voiced
                                // frame); partial: decoded end
  std::string text;             // whisper text, UTF-8
  std::vector<Word> words;
  float avg_prob = 0;
  bool degraded = false;  // audio inside was skipped (design 9.3)
  std::optional<FinalInfo> final;
};

struct NarrationIntent {
  std::int64_t intent_id = 0;
  std::string text;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
};

}  // namespace democue
