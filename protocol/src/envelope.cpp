#include "democue/protocol/envelope.h"

#include <chrono>
#include <optional>
#include <string>
#include <variant>

#include "democue/protocol/errors.h"

namespace democue::proto {

namespace {

using json = nlohmann::ordered_json;

template <class T>
json or_null(const std::optional<T>& value) {
  return value ? json(*value) : json(nullptr);
}

json error_json(const Error& error) {
  return {
      {"code", info(error.code).name},
      {"message", error.message},
      {"retryable", info(error.code).retryable},
      {"details", error.details},
  };
}

}  // namespace

json envelope(const Meta& meta, const Reply& reply) {
  const auto* data = std::get_if<json>(&reply);
  return {
      {"ok", data != nullptr},
      {"data", data != nullptr ? *data : json(nullptr)},
      {"error", data != nullptr ? json(nullptr) : error_json(std::get<Error>(reply))},
      {
          "meta",
          {
              {"command", or_null(meta.command)},
              {"session_id", or_null(meta.session_id)},
              {"now_ms", or_null(meta.now_ms)},
              {"engine_version", DEMOCUE_VERSION},
              {"elapsed_ms", 0},
          },
      },
  };
}

std::string finish(json envelope, std::chrono::steady_clock::time_point started) {
  const auto elapsed = std::chrono::steady_clock::now() - started;
  // update, not at(): a daemon's line is printed even if it left elapsed_ms out.
  envelope.at("meta").update(
      {{"elapsed_ms", std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()}});
  // Replace, not throw: argv may carry bytes that are not UTF-8, and the agent still gets JSON.
  return envelope.dump(-1, ' ', false, json::error_handler_t::replace);
}

int exit_code(const json& envelope) {
  if (envelope.at("ok").get<bool>()) {
    return kExitOk;
  }
  const bool argument = envelope.at("error").at("code") == info(ErrorCode::kInvalidArgument).name;
  return argument ? kExitArgument : kExitError;
}

}  // namespace democue::proto
