#pragma once

#include <vector>

#include "democue/compare/report.h"
#include "screen.h"

namespace democue::compare {

// design.md 7.8 with D-10 A (generic rules only): a summary count against the matching items of a
// list on the same screen (only with Thresholds::count_mismatch), one label with two values, and
// two exclusive state badges. Reads box
// geometry and whole blocks only; the OCR reading order is unreliable
// (docs/decisions/ocr-recognition-cer.md).
std::vector<ConsistencyFinding> check_consistency(const ScreenText& screen,
                                                  const Thresholds& thresholds);

}  // namespace democue::compare
