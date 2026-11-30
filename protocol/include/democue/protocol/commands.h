#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "democue/protocol/errors.h"

namespace democue::proto {

enum class Command : std::uint8_t {
  kStart,
  kStop,
  kObserve,
  kCheck,
  kWaitChange,
  kWaitSpeechEnd,
  kReport,
  kAnalyze,
};

enum class Kind : std::uint8_t {
  kString,
  kPath,
  kInt,
  kNumber,
  kTime,
  kBBox,
  kEnum,
  kList,
  kSwitch,
};

struct Flag {
  std::string_view name;  // without "--"
  Kind kind;
  double min = 0;  // kInt, kNumber; kString: length in characters
  double max = 0;
  // The `= {}` let table rows leave these out, which clang-tidy also calls redundant.
  std::span<const std::string_view> values = {};  // NOLINT(readability-redundant-member-init)
  std::optional<std::string_view> fallback = {};  // NOLINT(readability-redundant-member-init)
  bool required = false;                          // with `with`: required wherever it is allowed
  std::string_view group = {};                    // NOLINT(readability-redundant-member-init)
  // Allowed only when one holds: "flag" (given) or "flag=value" (given or default).
  std::span<const std::string_view> with = {};  // NOLINT(readability-redundant-member-init)
};

struct CommandSpec {
  Command command;
  std::string_view name;
  std::span<const Flag> flags;
  // How long the CLI waits for the reply: reply_ms plus the value of reply_flag when set;
  // nullopt waits without limit.
  std::optional<std::int64_t> reply_ms;
  std::string_view reply_flag;
};

// The argument table of design.md 8.2-8.9, indexed by Command: the one source both the CLI and
// the daemon validate with.
extern const std::array<CommandSpec, 8> kCommands;

// The flag `name` of `spec`, the global "session" included; nullptr when there is none.
const Flag* find_flag(const CommandSpec& spec, std::string_view name);

// Flags as typed, without "--"; a switch is "true". After the CLI's rewrite (absolute paths,
// --text-file read into --text) this is also what goes on the wire.
struct RawRequest {
  Command command;
  std::optional<std::string> session;  // --session; nullopt: the running or last session
  std::map<std::string, std::string, std::less<>> flags;
};

// Splits argv (argv[0] is the program) into a command and its flags: syntax only.
std::variant<RawRequest, Error> read_argv(std::span<const std::string_view> argv);

// "democue <command> <flags...>" as the table defines it.
std::string usage(const CommandSpec& spec);

// The design.md 9.6 request line: {"cmd":...,"args":{flag: value as typed, switch: true},
// "session":...}.
std::string request_line(const RawRequest& raw);

// The inverse of request_line, for the daemon: the command, session and flags of `line`, a switch
// as "true". INVALID_ARGUMENT when the line is not such a request; parse_request checks the rest.
std::variant<RawRequest, Error> read_request_line(std::string_view line);

// How long the CLI waits for the reply to `raw` (a validated request); nullopt: without limit.
std::optional<std::chrono::milliseconds> reply_timeout(const RawRequest& raw);

// A <bbox> value (design.md 8.1): x, y, w, h in source frame pixels.
struct BBox {
  std::int64_t x;
  std::int64_t y;
  std::int64_t w;
  std::int64_t h;
};

}  // namespace democue::proto
