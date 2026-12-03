#pragma once

#include <cassert>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/speech.h"
#include "democue_test/kiwi_morphs.h"

namespace democue::compare::test {

inline constexpr std::int64_t kWordMs = 400;
inline constexpr int kWidth = 1920;
inline constexpr int kHeight = 1080;
inline constexpr int kRowHeight = 40;
inline constexpr int kColumnX = 100;
inline constexpr int kColumnWidth = 300;

// A scene whose OCR read `texts`, one block per row from the top left.
inline Scene ready(std::int64_t id, std::int64_t t0, std::int64_t t1,
                   std::vector<std::string> texts) {
  OcrResult ocr{.image_w = kWidth, .image_h = kHeight, .blocks = {}};
  int y = 0;
  for (std::string& text : texts) {
    ocr.blocks.push_back({
        .text = std::move(text),
        .confidence = 1,
        .box = {.x = kColumnX, .y = y, .w = kColumnWidth, .h = kRowHeight},
    });
    y += 2 * kRowHeight;
  }
  return {.scene_id = id, .t_start_ms = t0, .t_end_ms = t1, .ocr = std::move(ocr)};
}

// A final whose words are kWordMs long and back to back from t0, tagged as Kiwi tags them.
inline Utterance final_at(std::int64_t t0, std::string_view text, std::int64_t id = 0) {
  Utterance u;
  u.utterance_id = id;
  u.t_start_ms = t0;
  u.text = text;
  std::int64_t t = t0;
  for (const std::string& w : split_words(text)) {
    u.words.push_back({
        .text = w,
        .t_start_ms = t,
        .t_end_ms = t + kWordMs,
        .prob = 1,
        .morphs = democue::test::kiwi_morphs(w),
    });
    t += kWordMs;
  }
  u.t_end_ms = t;
  u.final = FinalInfo{};
  return u;
}

inline const SpeechCheck& speech_of(const NarrationCheck& check) {
  assert(check.speech.has_value());
  return *check.speech;
}

inline const Heard& heard_of(const NarrationCheck& check) {
  assert(check.heard.has_value());
  return *check.heard;
}

inline const SyncScore& sync_of(const NarrationCheck& check) {
  return std::get<SyncScore>(check.screen);
}

// The content terms of `sync` that no block matched, in heard order.
inline std::vector<std::string> unmatched(const SyncScore& sync) {
  std::vector<std::string> out;
  for (const TermEvidence& t : sync.terms) {
    if (!t.match) {
      out.push_back(t.term);
    }
  }
  return out;
}

}  // namespace democue::compare::test
