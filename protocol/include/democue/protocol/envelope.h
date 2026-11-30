#pragma once

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "democue/protocol/errors.h"

namespace democue::proto {

// design.md 8.1 exit codes.
inline constexpr int kExitOk = 0;
inline constexpr int kExitError = 1;
inline constexpr int kExitArgument = 2;

struct Meta {
  std::optional<std::string_view> command;  // nullopt: argv named no known command
  std::optional<std::string> session_id;
  std::optional<std::int64_t> now_ms;  // nullopt: no engine answered
};

// A command's `data` on success, or its error.
using Reply = std::variant<nlohmann::ordered_json, Error>;

// The design.md 8.1 envelope; meta.elapsed_ms is 0 because only the CLI process knows it.
nlohmann::ordered_json envelope(const Meta& meta, const Reply& reply);

// The CLI's last step: sets meta.elapsed_ms from `started` and returns the line to print.
std::string finish(nlohmann::ordered_json envelope, std::chrono::steady_clock::time_point started);

// 0 when ok, 2 for INVALID_ARGUMENT, 1 for any other error. The only place exit codes are decided.
int exit_code(const nlohmann::ordered_json& envelope);

}  // namespace democue::proto
