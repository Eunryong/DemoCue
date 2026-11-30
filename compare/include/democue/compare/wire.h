#pragma once

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/protocol/time.h"

namespace democue::compare {

// findings[index] as design.md 8.10 ConsistencyFinding. finding_id numbers the findings of one
// kind within a scene in `findings` order (6.7), so pass the scene's or the session's whole list.
nlohmann::ordered_json finding_json(std::span<const ConsistencyFinding> findings,
                                    std::size_t index);

// A design.md 8.10 Timestamp: wall is null without a wall clock (offline analysis).
nlohmann::ordered_json timestamp(std::int64_t t_ms, const std::optional<proto::WallClock>& wall);

// design.md 8.5 speech, screen, cause and consistency of one verdict over `snapshot`, with 6.6
// names. The check response adds its ids and status to it; a report item of a check carries it as
// evidence. speech is null for a heard sentence (no comparison 1); its actual_start, actual_end
// and heard_text are null when nothing was heard, and delay_ms and overlap for a script line.
// screen.window is the heard span widened by window_ms (null when unheard) and scenes are the
// scenes it touches; consistency holds the findings of those scenes, numbered within `findings`
// (pass the whole list, see finding_json).
nlohmann::ordered_json check_data(const NarrationCheck& check, const Snapshot& snapshot,
                                  std::span<const ConsistencyFinding> findings,
                                  const Thresholds& thresholds,
                                  const std::optional<proto::WallClock>& wall);

}  // namespace democue::compare
