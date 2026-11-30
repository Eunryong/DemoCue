#pragma once

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>

#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/snapshot.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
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

// design.md 8.8 data for `report` of `session` (with 8.9 input and processing when the session has
// analyze inputs), or INVALID_ARGUMENT for a cursor no report gave. Items are analyze()'s problems
// plus a pipeline_gap per scene whose OCR was dropped, with include_ok every check without a
// problem too, filtered by type and severity, in time order, and paged by limit and the cursor
// "o:<offset>". partial: the session has no summary.json yet. summary counts every problem, not
// the page. `thresholds` are the ones `report` was computed with; they are echoed for tuning.
proto::Reply report_reply(const SessionDir& session, const Report& report,
                          const Thresholds& thresholds, const proto::ReportArgs& args);

}  // namespace democue::compare
