#pragma once

#include <string_view>

namespace democue {

// Project version from CMake, reported to agents as meta.engine_version (design.md 8.1).
std::string_view engine_version();

}  // namespace democue
