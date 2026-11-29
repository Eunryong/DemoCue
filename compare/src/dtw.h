#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "democue/compare/report.h"
#include "sync.h"

namespace democue::compare {

// A comparable unit for the scene alignment: its terms and where it was heard.
struct AlignedUnit {
  const UnitTerms* terms = nullptr;
  std::int64_t t0_ms = 0;
  std::int64_t t1_ms = 0;
};

// design.md 7.7: monotone alignment of units (heard order) to ready screens (time order), many
// units per screen, screens may be skipped. cost(i, k) = 1 - screen_score + lambda x |centre(u_i)
// - centre(k)| / 1 s. Returns per unit the signed distance from its centre to the aligned
// screen's span (0 inside it, positive when the aligned screen comes later), when at least
// T_shift.
std::vector<std::optional<std::int64_t>> dtw_offsets(std::span<const AlignedUnit> units,
                                                     const MatchTable& table,
                                                     const Screens& screens,
                                                     const Thresholds& thresholds);

}  // namespace democue::compare
