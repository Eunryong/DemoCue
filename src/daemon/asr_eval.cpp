#include "asr_eval.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "democue/audio_ring.h"
#include "democue/compare/normalize.h"
#include "democue/shared/report_names.h"
#include "democue/shared/wire_name.h"
#include "democue/speech.h"
#include "democue/speech_segmenter.h"

namespace democue::dev {

namespace {

// The comma pauses of the `say -v Yuna` narration are longer than this and the gaps inside words
// are shorter (stage 4 prototype, docs/decisions/asr-p3.md).
constexpr std::int64_t kMinPauseMs = 150;
constexpr std::int64_t kFrameMs = kVadFrameSamples / kSamplesPerMs;
constexpr double kP50 = 0.5;
constexpr double kP95 = 0.95;

std::int64_t nearest_rank(const std::vector<std::int64_t>& sorted, double q) {
  const auto rank = static_cast<std::size_t>(std::ceil(q * static_cast<double>(sorted.size())));
  return sorted.at(std::max<std::size_t>(rank, 1) - 1);
}

}  // namespace

std::string diff_label(std::string_view kind, std::string_view intended, std::string_view heard) {
  std::string out(kind);
  out += ':' + compare::normalize_text(intended);
  if (!intended.empty() && !heard.empty()) {
    out += '>';
  }
  return out + compare::normalize_text(heard);
}

std::vector<std::string> expected_labels(std::string_view expected) {
  std::vector<std::string> out;
  for (const std::string& entry : compare::split_words(expected)) {
    const std::size_t colon = entry.find(':');
    if (entry == "-" || colon == std::string::npos) {
      continue;
    }
    const std::string_view kind = std::string_view(entry).substr(0, colon);
    const std::string_view rest = std::string_view(entry).substr(colon + 1);
    const std::size_t arrow = rest.find('>');
    if (kind == wire_name(DiffKind::kInserted)) {
      out.push_back(diff_label(kind, "", rest));
    } else if (arrow == std::string_view::npos) {
      out.push_back(diff_label(kind, rest, ""));
    } else {
      out.push_back(diff_label(kind, rest.substr(0, arrow), rest.substr(arrow + 1)));
    }
  }
  return out;
}

DiffScore score_diffs(std::vector<std::string> reported, std::vector<std::string> expected) {
  DiffScore score;
  for (std::string& label : reported) {
    const auto it = std::ranges::find(expected, label);
    if (it == expected.end()) {
      score.false_pos.push_back(std::move(label));
    } else {
      expected.erase(it);
      score.true_pos.push_back(std::move(label));
    }
  }
  score.false_neg = std::move(expected);
  return score;
}

ExactStats exact_stats(std::vector<std::int64_t> values) {
  if (values.empty()) {
    return {};
  }
  std::ranges::sort(values);
  return {
      .p50 = nearest_rank(values, kP50),
      .p95 = nearest_rank(values, kP95),
      .max = values.back(),
      .count = values.size(),
  };
}

std::optional<SpeechAnchors> find_anchors(std::span<const float> pcm, std::int64_t begin_ms,
                                          std::int64_t end_ms) {
  std::vector<std::int64_t> voiced;  // start of each voiced frame
  for (std::int64_t t = begin_ms; t + kFrameMs <= end_ms; t += kFrameMs) {
    const auto first = static_cast<std::size_t>(t * kSamplesPerMs);
    if (first + kVadFrameSamples > pcm.size()) {
      break;
    }
    if (frame_dbfs(pcm.subspan(first, kVadFrameSamples)) > kVoicedDbfs) {
      voiced.push_back(t);
    }
  }
  if (voiced.empty()) {
    return std::nullopt;
  }
  SpeechAnchors anchors{
      .onset_ms = voiced.front(),
      .offset_ms = voiced.back() + kFrameMs,
      .pauses = {},
  };
  for (std::size_t i = 1; i < voiced.size(); ++i) {
    const std::int64_t gap_start = voiced.at(i - 1) + kFrameMs;
    if (voiced.at(i) - gap_start >= kMinPauseMs) {
      anchors.pauses.push_back({.start_ms = gap_start, .end_ms = voiced.at(i)});
    }
  }
  return anchors;
}

void add_edge_errors(const SpeechAnchors& anchors, const std::vector<Word>& words,
                     EdgeErrors& out) {
  if (words.empty()) {
    return;
  }
  out.onset.push_back(words.front().t_start_ms - anchors.onset_ms);
  out.offset.push_back(words.back().t_end_ms - anchors.offset_ms);
  std::vector<std::size_t> commas;
  for (std::size_t i = 0; i < words.size(); ++i) {
    if (words.at(i).text.ends_with(',')) {
      commas.push_back(i);
    }
  }
  if (commas.size() != anchors.pauses.size()) {
    return;
  }
  for (std::size_t k = 0; k < commas.size(); ++k) {
    const std::size_t i = commas.at(k);
    out.pause.push_back(words.at(i).t_end_ms - anchors.pauses.at(k).start_ms);
    if (i + 1 < words.size()) {
      out.pause.push_back(words.at(i + 1).t_start_ms - anchors.pauses.at(k).end_ms);
    }
  }
}

}  // namespace democue::dev
