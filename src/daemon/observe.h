#pragma once

#include <cstdint>
#include <string_view>

#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/state_store.h"

namespace democue::daemon {

// design.md 8.4 scene.ocr_status.
std::string_view ocr_status(const LiveScene& scene);

// design.md 8.4 over the store at media time `now_ms`; data matches schemas/observe.json.
proto::Reply observe(const proto::ObserveArgs& args, const StateStore& store, std::int64_t now_ms,
                     const proto::WallClock& wall);

}  // namespace democue::daemon
