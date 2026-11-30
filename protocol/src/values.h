#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "democue/protocol/commands.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/time.h"

namespace democue::proto {

struct Choice {
  std::size_t index;  // into Flag::values
};

// A flag value as its Kind types it.
using Value = std::variant<std::string, std::filesystem::path, std::int64_t, double, TimeArg, BBox,
                           Choice, std::vector<Choice>, bool>;

// Every flag that applies to a request, keyed by name: as given, else its default.
using Values = std::map<std::string_view, Value, std::less<>>;

// INVALID_ARGUMENT naming `flag`, with the command's usage in the details.
Error invalid(const CommandSpec& spec, const Flag& flag, const std::string& message,
              nlohmann::ordered_json details = nlohmann::ordered_json::object());

// The flags of `raw` checked against its command's row of the table: kinds, ranges, exactly-one
// groups and only-with rules.
std::variant<Values, Error> values_of(const RawRequest& raw);

}  // namespace democue::proto
