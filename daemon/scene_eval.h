#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace democue::dev {

struct TimeRange {
  std::int64_t start_ms = 0;
  std::int64_t end_ms = 0;
};

// A labeled scene change; a crossfade spans its whole overlap, a cut has start == end.
struct LabeledTransition {
  std::int64_t start_ms = 0;
  std::int64_t end_ms = 0;
  bool cut = false;
};

// eval/ground_truth/scenes/<video>.json
struct SceneLabels {
  std::vector<LabeledTransition> transitions;  // sorted by start_ms, not overlapping
  std::vector<TimeRange> unlabeled;            // footage without labels
};

struct SceneScore {
  std::size_t true_pos = 0;
  std::size_t false_pos = 0;
  std::size_t false_neg = 0;
  std::size_t ignored = 0;  // unmatched detections inside unlabeled ranges
  std::size_t cut_found = 0;
  std::size_t cut_total = 0;
  std::size_t gradual_found = 0;
  std::size_t gradual_total = 0;
};

// Matches scene-start times to labels: a detection inside [start - tolerance, end + tolerance]
// of a label is a hit, and each label takes at most one detection. `detections` must be sorted.
SceneScore score_scenes(const std::vector<std::int64_t>& detections, const SceneLabels& labels,
                        std::int64_t tolerance_ms);

}  // namespace democue::dev
