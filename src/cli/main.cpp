#include <spawn.h>
#include <sys/fcntl.h>
#include <sys/file.h>  // IWYU pragma: keep -- flock(2) on Linux; macOS also declares it in fcntl.h
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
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
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "democue/protocol/commands.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/framing.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/shared/spawn.h"
#include "report.h"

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

proto::Error unreachable(const proto::RuntimeDir& runtime, const std::string& message) {
  json details = json::object();
  if (const auto pid = proto::lock_pid(runtime)) {
    details.emplace("pid", *pid);
  }
  return {.code = proto::ErrorCode::kEngineUnreachable, .message = message, .details = details};
}

constexpr std::chrono::milliseconds kSpawnRetry{5};
constexpr std::chrono::seconds kSpawnWait{1};
// The fds democued serve finds its sockets and lock on: 3 after stdin, stdout and stderr, and at
// most the listening socket and the lock.
constexpr int kFirstDaemonFd = 3;
constexpr int kMostDaemonFds = 2;
constexpr auto kOwnerOnly =
    static_cast<unsigned short>(fs::perms::owner_read | fs::perms::owner_write);

// A democued serve flag and the fd of this process it names.
struct DaemonFd {
  std::string_view flag;
  int fd;
};

proto::Error engine_error(const std::string& message, const fs::path& path) {
  return {
      .code = proto::ErrorCode::kEngineError,
      .message = message + ": " + std::error_code(errno, std::generic_category()).message(),
      .details = {{"path", path}},
  };
}

// democued serve in its own session with `fds` as fds 3, 4, ... and their flags naming them, no
// stdin or stdout, and stderr appended to democued.log (daemon-cli-stage6.md). Its own session also
// lets an analysis finish and register its log dir when the CLI that asked for it is killed.
std::optional<proto::Error> spawn_daemon(const proto::RuntimeDir& runtime,
                                         std::span<const DaemonFd> fds) {
  assert(std::ssize(fds) <= kMostDaemonFds);
  const fs::path daemon = proto::sibling_executable("democued");
  std::vector<std::string> args{daemon.string(), "serve"};
  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  for (int slot = kFirstDaemonFd; const DaemonFd& mapped : fds) {
    posix_spawn_file_actions_adddup2(&actions, mapped.fd, slot);
    args.emplace_back(mapped.flag);
    args.push_back(std::to_string(slot++));
  }
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, runtime.daemon_log.c_str(),
                                   O_WRONLY | O_APPEND | O_CREAT, kOwnerOnly);
  posix_spawnattr_t attributes{};
  posix_spawnattr_init(&attributes);
  democue::keep_fds_below(attributes, actions, POSIX_SPAWN_SETSID,
                          kFirstDaemonFd + static_cast<int>(fds.size()));
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (std::string& arg : args) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);
  pid_t pid = 0;  // NOLINT(misc-include-cleaner): pid_t lives in a private Darwin header
  const int failed =
      posix_spawn(&pid, args.front().c_str(), &actions, &attributes, argv.data(), environ);
  posix_spawnattr_destroy(&attributes);
  posix_spawn_file_actions_destroy(&actions);
  if (failed != 0) {
    errno = failed;
    return engine_error("cannot start democued", daemon);
  }
  return std::nullopt;
}

// `fd` moved above the daemon's fds, so mapping one onto its slot cannot overwrite the other.
proto::UniqueFd above_daemon_fds(int fd) {
  const proto::UniqueFd original(fd);
  constexpr int kAbove = kFirstDaemonFd + kMostDaemonFds;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): fcntl(2) is variadic
  return proto::UniqueFd(fd < 0 ? -1 : ::fcntl(fd, F_DUPFD_CLOEXEC, kAbove));
}

// The lock is ours, so any socket file is stale: a live daemon would hold the lock.
std::variant<proto::UniqueFd, proto::Error> bind_and_spawn(const proto::RuntimeDir& runtime,
                                                           const proto::UniqueFd& lock) {
  std::error_code ignored;
  fs::remove(runtime.socket, ignored);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::ranges::copy(runtime.socket.native(), std::begin(address.sun_path));
  const proto::UniqueFd listening = above_daemon_fds(::socket(AF_UNIX, SOCK_STREAM, 0));
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
  if (::bind(listening.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 ||
      ::chmod(runtime.socket.c_str(), kOwnerOnly) != 0 ||
      ::listen(listening.get(), SOMAXCONN) != 0) {
    return engine_error("cannot listen on the daemon socket", runtime.socket);
  }
  const std::array fds{
      DaemonFd{.flag = "--listen-fd", .fd = listening.get()},
      DaemonFd{.flag = "--lock-fd", .fd = lock.get()},
  };
  if (auto error = spawn_daemon(runtime, fds)) {
    return *std::move(error);
  }
  // The connection waits in the backlog until the daemon accepts it: no polling, no race.
  proto::UniqueFd fd = connect_to(runtime.socket);
  if (fd.get() < 0) {
    return unreachable(runtime, "the spawned daemon's socket refuses connections");
  }
  return fd;
}

// start: the running daemon, or a new one on a socket this CLI binds (daemon-cli-stage6.md). While
// another CLI holds the lock it is spawning one, or a stopped daemon is still draining.
std::variant<proto::UniqueFd, proto::Error> connect_or_spawn(const proto::RuntimeDir& runtime) {
  const int opened = ::open(runtime.lock.c_str(), O_RDWR | O_CREAT, kOwnerOnly);  // NOLINT: vararg
  const proto::UniqueFd lock = above_daemon_fds(opened);
  if (lock.get() < 0) {
    return engine_error("cannot open the daemon lock", runtime.lock);
  }
  const auto deadline = std::chrono::steady_clock::now() + kSpawnWait;
  for (;;) {
    if (proto::UniqueFd fd = connect_to(runtime.socket); fd.get() >= 0) {
      return fd;
    }
    if (::flock(lock.get(), LOCK_EX | LOCK_NB) == 0) {
      return bind_and_spawn(runtime, lock);
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return unreachable(runtime, "another process holds the daemon lock and does not answer");
    }
    std::this_thread::sleep_for(kSpawnRetry);
  }
}

// No daemon answers: the registry tells a finished session from a crashed one (design.md 8.1).
proto::Reply diagnose(const proto::RuntimeDir& runtime, const proto::RawRequest& raw,
                      proto::Meta& meta) {
  auto found = proto::find_session(runtime.registry, raw.session);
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

bool is_envelope(const json& line) {
  return line.is_object() && line.contains("ok") && line.at("ok").is_boolean() &&
         line.contains("meta") && line.at("meta").is_object() &&
         (line.at("ok").get<bool>() ||
          (line.contains("error") && line.at("error").is_object() &&
           line.at("error").contains("code") && line.at("error").at("code").is_string()));
}

// One request line out, one envelope line back (design.md 9.6), or how the exchange broke off.
std::variant<json, proto::LineFailure> exchange(const proto::UniqueFd& fd,
                                                const proto::RawRequest& raw,
                                                const proto::Meta& meta, proto::Deadline deadline) {
  if (auto failure = proto::write_line(fd.get(), proto::request_line(raw), deadline)) {
    return *failure;
  }
  const auto line = proto::read_line(fd.get(), deadline);
  if (const auto* failure = std::get_if<proto::LineFailure>(&line)) {
    return *failure;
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

json ask_daemon(const proto::RawRequest& raw, proto::Meta meta) {
  auto runtime = proto::runtime_dir();
  if (auto* error = std::get_if<proto::Error>(&runtime)) {
    return proto::envelope(meta, *error);
  }
  const auto& dir = std::get<proto::RuntimeDir>(runtime);
  proto::UniqueFd fd;
  if (raw.command == proto::Command::kStart) {
    auto connected = connect_or_spawn(dir);
    if (auto* error = std::get_if<proto::Error>(&connected)) {
      return proto::envelope(meta, *error);
    }
    fd = std::get<proto::UniqueFd>(std::move(connected));
  } else if (fd = connect_to(dir.socket); fd.get() < 0) {
    const proto::Reply reply = diagnose(dir, raw, meta);
    return proto::envelope(meta, reply);
  }
  const auto timeout = proto::reply_timeout(raw);
  const proto::Deadline deadline =
      timeout ? proto::Deadline(std::chrono::steady_clock::now() + *timeout) : std::nullopt;
  auto replied = exchange(fd, raw, meta, deadline);
  if (const auto* failure = std::get_if<proto::LineFailure>(&replied)) {
    const bool late = *failure == proto::LineFailure::kTimedOut;
    return proto::envelope(meta, unreachable(dir, late ? "the daemon did not reply in time"
                                                       : "the daemon closed without a reply"));
  }
  return std::get<json>(std::move(replied));
}

// analyze (daemon-cli-stage6.md): a democued of its own on a socketpair, waited for without a
// deadline however long the video takes (D-29 A).
json analyze_one_shot(const proto::RawRequest& raw, const proto::Meta& meta) {
  auto runtime = proto::runtime_dir();
  if (auto* error = std::get_if<proto::Error>(&runtime)) {
    return proto::envelope(meta, *error);
  }
  const auto& dir = std::get<proto::RuntimeDir>(runtime);
  std::array<int, 2> ends{};
  if (::socketpair(AF_UNIX, SOCK_STREAM, 0, ends.data()) != 0) {
    return proto::envelope(meta, engine_error("cannot make the daemon's socket pair", dir.dir));
  }
  const proto::UniqueFd ours(ends.at(0));
  proto::UniqueFd theirs = above_daemon_fds(ends.at(1));
  if (auto error =
          spawn_daemon(dir, std::array{DaemonFd{.flag = "--conn-fd", .fd = theirs.get()}})) {
    return proto::envelope(meta, *error);
  }
  theirs.reset();  // the daemon's copy is then the last, so its exit reaches us as EOF
  auto replied = exchange(ours, raw, meta, std::nullopt);
  if (std::holds_alternative<proto::LineFailure>(replied)) {
    return proto::envelope(meta, proto::Error{
                                     .code = proto::ErrorCode::kEngineError,
                                     .message = "democued ended without a reply",
                                     .details = {{"log", dir.daemon_log}},
                                 });
  }
  return std::get<json>(std::move(replied));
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
  auto parsed = proto::parse_request(request);
  if (auto* error = std::get_if<proto::Error>(&parsed)) {
    return proto::envelope(meta, *error);
  }
  if (request.command == proto::Command::kReport) {
    return democue::cli::report_locally(std::get<proto::Request>(parsed), meta);
  }
  if (request.command == proto::Command::kAnalyze) {
    return analyze_one_shot(request, meta);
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
