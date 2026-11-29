#include "scene_eval.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace democue::dev {

SceneScore score_scenes(const std::vector<std::int64_t>& detections, const SceneLabels& labels,
                        std::int64_t tolerance_ms) {
  assert(std::ranges::is_sorted(detections));
  SceneScore score;
  std::vector<bool> matched(detections.size(), false);
  std::size_t next = 0;
  for (const LabeledTransition& label : labels.transitions) {
    (label.cut ? score.cut_total : score.gradual_total) += 1;
    while (next < detections.size() && detections.at(next) < label.start_ms - tolerance_ms) {
      ++next;
    }
    if (next < detections.size() && detections.at(next) <= label.end_ms + tolerance_ms) {
      matched.at(next++) = true;
      ++score.true_pos;
      (label.cut ? score.cut_found : score.gradual_found) += 1;
    } else {
      ++score.false_neg;
    }
  }
  for (std::size_t i = 0; i < detections.size(); ++i) {
    if (matched.at(i)) {
      continue;
    }
    const auto inside = [&](const TimeRange& r) {
      return r.start_ms <= detections.at(i) && detections.at(i) <= r.end_ms;
    };
    (std::ranges::any_of(labels.unlabeled, inside) ? score.ignored : score.false_pos) += 1;
  }
  return score;
}

}  // namespace democue::dev
