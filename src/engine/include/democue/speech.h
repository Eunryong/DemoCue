#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace democue {

// One morpheme of a heard word by Kiwi (D-7). begin and end count code points of the word's own
// text, so a part of the word as spoken can be cut out of it ("지도에서": 지도/NNG 0-2, 에서/JKB
// 2-4).
struct Morph {
  std::string form;  // Kiwi's base form, which may differ from the text it covers ("했" -> "하")
  std::string tag;   // Sejong tag as Kiwi writes it: NNG, JKB, EF, ...
  std::int32_t begin = 0;
  std::int32_t end = 0;

  friend bool operator==(const Morph&, const Morph&) = default;
};

struct Word {
  std::string text;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
  float prob = 0;
  // Kiwi's morphemes of `text` in order (D-7). Set on finals only.
  std::vector<Morph> morphs;
};

struct FinalInfo {  // present only on finals (status is derived, design 6.4)
  // Session time when the final was ready - speech end; nullopt at speed=max.
  std::optional<std::int64_t> asr_latency_ms;
  std::int64_t decode_ms = 0;
};

struct Utterance {
  std::int64_t utterance_id = 0;
  std::int64_t t_start_ms = 0;  // VAD onset (first voiced frame)
  // Final: energy silence start (first silent frame after last voiced frame); partial: decoded end.
  std::int64_t t_end_ms = 0;
  std::string text;  // whisper text, UTF-8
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
