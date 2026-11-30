#include <sys/socket.h>
#include <sys/un.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "democue/protocol/commands.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/framing.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"

namespace {

namespace fs = std::filesystem;
namespace proto = democue::proto;
using json = nlohmann::ordered_json;

std::optional<std::string_view> command_name(std::span<const std::string_view> argv) {
  const auto* spec = argv.size() < 2 ? proto::kCommands.end()
                                     : std::ranges::find(proto::kCommands, argv.subspan(1).front(),
                                                         &proto::CommandSpec::name);
  return spec == proto::kCommands.end() ? std::nullopt : std::optional(spec->name);
}

std::optional<std::string> read_text(const std::string& path) {
  std::ifstream file;
  if (path != "-") {
    file.open(path);
  }
  std::istream& in = path == "-" ? std::cin : file;
  std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (!in.good() && !in.eof()) {
    return std::nullopt;
  }
  // A file's last newline ends the file, not the narration.
  while (text.ends_with('\n') || text.ends_with('\r')) {
    text.pop_back();
  }
  return text;
}

proto::Error argument_error(const proto::CommandSpec& spec, std::string_view flag,
                            const std::string& message) {
  const std::string name = "--" + std::string(flag);
  return {
      .code = proto::ErrorCode::kInvalidArgument,
      .message = name + ": " + message,
      .details = {{"flag", name}, {"usage", proto::usage(spec)}},
  };
}

// The daemon runs in another directory and has no stdin, so the CLI makes paths absolute and
// sends the --text-file contents as --text before the request leaves this process.
std::optional<proto::Error> resolve(proto::RawRequest& raw) {
  const proto::CommandSpec& spec = proto::kCommands.at(static_cast<std::size_t>(raw.command));
  for (const proto::Flag& flag : spec.flags) {
    const auto given = raw.flags.find(flag.name);
    const auto value =
        given != raw.flags.end() ? std::optional<std::string_view>(given->second) : flag.fallback;
    if (flag.kind != proto::Kind::kPath || flag.name == "text-file" || !value || value->empty()) {
      continue;
    }
    std::error_code ec;
    const fs::path absolute = fs::absolute(*value, ec).lexically_normal();
    if (ec) {
      return argument_error(spec, flag.name, "cannot make the path absolute: " + ec.message());
    }
    raw.flags.insert_or_assign(std::string(flag.name), absolute.string());
  }
  const auto file = raw.flags.find("text-file");
  if (file == raw.flags.end() || raw.flags.contains("text")) {
    return std::nullopt;  // with both given, parse_request reports the exactly-one rule
  }
  auto text = read_text(file->second);
  if (!text) {
    return argument_error(spec, "text-file", "cannot read " + file->second);
  }
  raw.flags.erase(file);
  raw.flags.emplace("text", *std::move(text));
  return std::nullopt;
}

proto::UniqueFd connect_to(const fs::path& socket_path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::ranges::copy(socket_path.native(), std::begin(address.sun_path));  // fits: runtime_dir()
  proto::UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
  if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
    fd.reset();
  }
  return fd;
}

// No daemon answers: the registry tells a finished session from a crashed one (design.md 8.1).
proto::Reply diagnose(const proto::RuntimeDir& runtime, const proto::RawRequest& raw,
                      proto::Meta& meta) {
  auto found = proto::find_session(runtime, raw.session);
  if (auto* error = std::get_if<proto::Error>(&found)) {
    return std::move(*error);
  }
  const auto& record = std::get<std::optional<proto::SessionRecord>>(found);
  std::error_code ec;
  if (!record || fs::exists(record->log_dir / "summary.json", ec)) {
    return proto::Error{
        .code = proto::ErrorCode::kSessionNotStarted,
        .message = "no session is running; run democue start",
    };
  }
  meta.session_id = record->session_id;
  return proto::Error{
      .code = proto::ErrorCode::kEngineUnreachable,
      .message = "the session's daemon is gone without finishing",
      .details = {{"session_id", record->session_id}, {"log_dir", record->log_dir}},
  };
}

proto::Error unreachable(const proto::RuntimeDir& runtime, const std::string& message) {
  json details = json::object();
  if (const auto pid = proto::lock_pid(runtime)) {
    details.emplace("pid", *pid);
  }
  return {.code = proto::ErrorCode::kEngineUnreachable, .message = message, .details = details};
}

bool is_envelope(const json& line) {
  return line.is_object() && line.contains("ok") && line.at("ok").is_boolean() &&
         line.contains("meta") && line.at("meta").is_object() &&
         (line.at("ok").get<bool>() ||
          (line.contains("error") && line.at("error").is_object() &&
           line.at("error").contains("code") && line.at("error").at("code").is_string()));
}

// One request line out, one envelope line back (design.md 9.6).
json ask_daemon(const proto::RawRequest& raw, proto::Meta meta) {
  auto runtime = proto::runtime_dir();
  if (auto* error = std::get_if<proto::Error>(&runtime)) {
    return proto::envelope(meta, *error);
  }
  const auto& dir = std::get<proto::RuntimeDir>(runtime);
  const proto::UniqueFd fd = connect_to(dir.socket);
  if (fd.get() < 0) {
    const proto::Reply reply = diagnose(dir, raw, meta);
    return proto::envelope(meta, reply);
  }
  const auto timeout = proto::reply_timeout(raw);
  const proto::Deadline deadline =
      timeout ? proto::Deadline(std::chrono::steady_clock::now() + *timeout) : std::nullopt;
  if (proto::write_line(fd.get(), proto::request_line(raw), deadline)) {
    return proto::envelope(meta, unreachable(dir, "the daemon does not take requests"));
  }
  const auto line = proto::read_line(fd.get(), deadline);
  if (const auto* failure = std::get_if<proto::LineFailure>(&line)) {
    const bool late = *failure == proto::LineFailure::kTimedOut;
    return proto::envelope(meta, unreachable(dir, late ? "the daemon did not reply in time"
                                                       : "the daemon closed without a reply"));
  }
  auto reply = json::parse(std::get<std::string>(line), nullptr, false);
  if (!is_envelope(reply)) {
    return proto::envelope(meta, proto::Error{
                                     .code = proto::ErrorCode::kEngineError,
                                     .message = "the daemon's reply is not an envelope",
                                 });
  }
  return reply;
}

json run(std::span<const std::string_view> argv) {
  const proto::Meta meta{
      .command = command_name(argv),
      .session_id = std::nullopt,
      .now_ms = std::nullopt,
  };
  auto raw = proto::read_argv(argv);
  if (auto* error = std::get_if<proto::Error>(&raw)) {
    return proto::envelope(meta, *error);
  }
  auto& request = std::get<proto::RawRequest>(raw);
  if (auto error = resolve(request)) {
    return proto::envelope(meta, *error);
  }
  if (auto parsed = proto::parse_request(request); std::holds_alternative<proto::Error>(parsed)) {
    return proto::envelope(meta, std::get<proto::Error>(parsed));
  }
  return ask_daemon(request, meta);
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only bad_alloc escapes, and then dying is right
int main(int argc, char** argv) {
  const auto started = std::chrono::steady_clock::now();
  const std::vector<std::string_view> args(argv, std::next(argv, argc));
  const json envelope = run(args);
  std::cout << proto::finish(envelope, started) << '\n';
  return proto::exit_code(envelope);
}
