#pragma once

#include <nlohmann/json.hpp>

#include "democue/compare/report.h"

namespace democue::compare {

// The wire names of design.md 6.6 cause, shared by the check and report JSON.
NLOHMANN_JSON_SERIALIZE_ENUM(Cause, {
                                        {Cause::kNone, "none"},
                                        {Cause::kTts, "tts"},
                                        {Cause::kScreenTiming, "screen_timing"},
                                        {Cause::kContent, "content"},
                                        {Cause::kUnknown, "unknown"},
                                    })

}  // namespace democue::compare
