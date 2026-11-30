#include "democue/version.h"

#include <string_view>

namespace democue {

std::string_view engine_version() { return DEMOCUE_VERSION; }

}  // namespace democue
