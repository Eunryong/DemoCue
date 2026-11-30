#pragma once

#include <cstdint>

#include "democue/compare/report.h"
#include "democue/speech.h"

namespace democue::compare {

// The intent as comparison 1 reads it (design.md 7.2): an open end, still speaking, is taken as
// now, and an interval never ends before it starts.
NarrationIntent closed_at(const TimedIntent& intent, std::int64_t now_ms);

}  // namespace democue::compare
