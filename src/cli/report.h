#pragma once

#include <nlohmann/json.hpp>

#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"

namespace democue::cli {

// The envelope of `democue report` (design.md 8.8), built in this process from the session's log
// directory on disk: no daemon is asked, live or finished.
nlohmann::ordered_json report_locally(const proto::Request& request, proto::Meta meta);

}  // namespace democue::cli
