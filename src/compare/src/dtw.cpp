#include "dtw.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "sync.h"

namespace democue::compare {
namespace {

constexpr double kMsPerSecond = 1000;

std::int64_t centre(std::int64_t t0, std::int64_t t1) { return t0 + ((t1 - t0) / 2); }

std::int64_t distance_to(std::int64_t t, const Scene& scene) {
  if (t < scene.t_start_ms) {
    return scene.t_start_ms - t;
  }
  return t > scene.t_end_ms ? scene.t_end_ms - t : 0;
}

// dp[i][k] = cost(i, k) + min over k' <= k of dp[i - 1][k'].
std::vector<double> accumulate(std::span<const AlignedUnit> units, const MatchTable& table,
                               const Screens& screens, const Thresholds& thresholds) {
  const std::size_t m = screens.ready.size();
  std::vector<double> dp(units.size() * m);
  for (std::size_t i = 0; i < units.size(); ++i) {
    const AlignedUnit& unit = units.subspan(i).front();
    const std::int64_t c = centre(unit.t0_ms, unit.t1_ms);
    double best_before = 0;
    for (std::size_t k = 0; k < m; ++k) {
      const Scene& scene = ready_scene_of(screens, k);
      const double gap_s =
          static_cast<double>(std::abs(c - centre(scene.t_start_ms, scene.t_end_ms))) /
          kMsPerSecond;
      const double cost = 1 - screen_score(*unit.terms, k, table, thresholds) +
                          (thresholds.dtw_lambda_per_s * gap_s);
      if (i > 0) {
        best_before =
            k == 0 ? dp.at(((i - 1) * m)) : std::min(best_before, dp.at(((i - 1) * m) + k));
      }
      dp.at((i * m) + k) = cost + best_before;
    }
  }
  return dp;
}

}  // namespace

std::vector<std::optional<std::int64_t>> dtw_offsets(std::span<const AlignedUnit> units,
                                                     const MatchTable& table,
                                                     const Screens& screens,
                                                     const Thresholds& thresholds) {
  std::vector<std::optional<std::int64_t>> out(units.size());
  const std::size_t m = screens.ready.size();
  if (units.empty() || m == 0) {
    return out;
  }
  const std::vector<double> dp = accumulate(units, table, screens, thresholds);
  std::size_t limit = m;  // the aligned screen of unit i is at or before that of unit i + 1
  for (std::size_t i = units.size(); i-- > 0;) {
    const auto row = std::span(dp).subspan(i * m, limit);
    const auto k = static_cast<std::size_t>(std::ranges::min_element(row) - row.begin());
    const AlignedUnit& unit = units.subspan(i).front();
    const Scene& scene = ready_scene_of(screens, k);
    const std::int64_t offset = distance_to(centre(unit.t0_ms, unit.t1_ms), scene);
    if (std::abs(offset) >= thresholds.dtw_report_ms) {
      out.at(i) = offset;
    }
    limit = k + 1;
  }
  return out;
}

}  // namespace democue::compare
