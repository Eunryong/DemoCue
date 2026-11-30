#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace democue::proto {

enum class ErrorCode : std::uint8_t {
  kSessionNotStarted,
  kSessionAlreadyRunning,
  kEngineUnreachable,
  kInvalidArgument,
  kSourceUnavailable,
  kRangeEvicted,
  kRangeInFuture,
  kModelLoadFailed,
  kEngineError,
};

struct ErrorInfo {
  std::string_view name;
  bool retryable;
};

// design.md 8.1, indexed by ErrorCode. schemas/envelope.json lists the same names; a protocol
// test fails when the two lists differ.
inline constexpr std::array<ErrorInfo, 9> kErrors{
    {
        {.name = "SESSION_NOT_STARTED", .retryable = false},
        {.name = "SESSION_ALREADY_RUNNING", .retryable = false},
        {.name = "ENGINE_UNREACHABLE", .retryable = true},
        {.name = "INVALID_ARGUMENT", .retryable = false},
        {.name = "SOURCE_UNAVAILABLE", .retryable = true},
        {.name = "RANGE_EVICTED", .retryable = false},
        {.name = "RANGE_IN_FUTURE", .retryable = true},
        {.name = "MODEL_LOAD_FAILED", .retryable = false},
        {.name = "ENGINE_ERROR", .retryable = false},
    },
};

// The name and retryable flag of `code`.
constexpr const ErrorInfo& info(ErrorCode code) {
  return kErrors.at(static_cast<std::size_t>(code));
}

struct Error {
  ErrorCode code;
  std::string message;
  nlohmann::ordered_json details = nlohmann::ordered_json::object();
};

}  // namespace democue::proto
