#pragma once

#include <nlohmann/json.hpp>

#include "democue/compare/report.h"

namespace democue::compare {

// The one list of Thresholds fields: read_thresholds checks keys and types against it and the
// report echoes it. A field missing here is neither overridable nor reported.
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Thresholds, term_match, sync, coverage, heard_line,
                                   ocr_confidence, window_ms, per_term_window, dtw_report_ms,
                                   dtw_lambda_per_s)

}  // namespace democue::compare
