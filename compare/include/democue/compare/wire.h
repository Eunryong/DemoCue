#pragma once

#include <cstddef>
#include <nlohmann/json.hpp>
#include <span>

#include "democue/compare/report.h"

namespace democue::compare {

// findings[index] as design.md 8.10 ConsistencyFinding. finding_id numbers the findings of one
// kind within a scene in `findings` order (6.7), so pass the scene's or the session's whole list.
nlohmann::ordered_json finding_json(std::span<const ConsistencyFinding> findings,
                                    std::size_t index);

}  // namespace democue::compare
