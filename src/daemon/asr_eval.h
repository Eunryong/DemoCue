#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "democue/speech.h"

namespace democue::dev {

// A comparison 1 difference in the eval/synthetic/README.md notation (`substituted:a>b`,
// `missing:a`, `inserted:b`), both sides normalized so whisper's spelling of a number or unit
// ("21km예요") equals the spoken form ("21킬로미터예요").
std::string diff_label(std::string_view kind, std::string_view intended, std::string_view heard);

// The labels of one `expected` cell: space-separated entries, "-" for none.
std::vector<std::string> expected_labels(std::string_view expected);

struct DiffScore {
  std::vector<std::string> true_pos;
  std::vector<std::string> false_pos;  // reported, not expected
  std::vector<std::string> false_neg;  // expected, not reported
};

// Matches reported labels to expected ones, each label at most once.
DiffScore score_diffs(std::vector<std::string> reported, std::vector<std::string> expected);

// Nearest-rank percentiles of exact values (design.md 9.5 p50/p95/max).
struct ExactStats {
  std::int64_t p50 = 0;
  std::int64_t p95 = 0;
  std::int64_t max = 0;
  std::size_t count = 0;
};
ExactStats exact_stats(std::vector<std::int64_t> values);

struct Pause {
  std::int64_t start_ms = 0;
  std::int64_t end_ms = 0;
};

// Where one narrated sentence is voiced by audio energy: the reference for word timestamps
// (design.md 10.5), because the synthetic narration has clean silence around words.
struct SpeechAnchors {
  std::int64_t onset_ms = 0;   // start of the first voiced 10 ms frame
  std::int64_t offset_ms = 0;  // end of the last voiced frame
  std::vector<Pause> pauses;   // unvoiced runs of at least 150 ms between them
};

// Anchors of the 16 kHz mono `pcm` (sample 0 at 0 ms) inside [begin_ms, end_ms); nullopt if no
// frame there is voiced.
std::optional<SpeechAnchors> find_anchors(std::span<const float> pcm, std::int64_t begin_ms,
                                          std::int64_t end_ms);

// Signed word-edge errors (word time minus anchor) of the words heard for one sentence.
struct EdgeErrors {
  std::vector<std::int64_t> onset;   // first word start
  std::vector<std::int64_t> offset;  // last word end
  // Ends of words written with a trailing comma and the starts of the words after them, when
  // those words and the pauses pair up one to one.
  std::vector<std::int64_t> pause;
};
void add_edge_errors(const SpeechAnchors& anchors, const std::vector<Word>& words, EdgeErrors& out);

}  // namespace democue::dev
