#include "server.h"

#include <sys/fcntl.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <list>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <variant>

#include "analyze.h"
#include "daemon.h"
#include "democue/protocol/commands.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/framing.h"
#include "democue/protocol/runtime.h"
#include "models.h"
#include "session.h"

namespace democue::daemon {

namespace {

using json = nlohmann::ordered_json;
using std::chrono::steady_clock;

// How often the accept loop checks Daemon::abandoned; the rules count in tens of seconds.
constexpr int kAbandonCheckMs = 1000;
// A CLI writes its request as soon as it connects and reads the reply as soon as it is written.
constexpr std::chrono::seconds kLineIo{5};
constexpr std::size_t kWakeDrainBytes = 64;

// The write end of the wake pipe and the signal flag: a signal handler can reach only globals.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
int g_wake_fd = -1;
volatile std::sig_atomic_t g_signal = 0;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

void wake(int fd) {
  const char byte = 0;
  // A full pipe already wakes the loop, so a short write loses nothing.
  [[maybe_unused]] const auto written = ::write(fd, &byte, 1);
}

extern "C" void on_signal(int signal) {
  g_signal = signal;
  wake(g_wake_fd);
}

void log_event(const json& event) {
  std::cerr << event.dump(-1, ' ', false, json::error_handler_t::replace) << '\n';
}

void write_pid(int lock_fd) {
  const std::string pid = std::to_string(::getpid()) + '\n';
  if (::ftruncate(lock_fd, 0) != 0 ||
      ::pwrite(lock_fd, pid.data(), pid.size(), 0) != std::ssize(pid)) {
    log_event({{"event", "lock_pid_not_written"}, {"errno", errno}});
  }
}

// One request line in, one envelope line out (design.md 9.6); `serve` turns the line into the
// reply. Logs a client that leaves before either.
template <class Serve>
void exchange(const proto::UniqueFd& connection, Serve serve) {
  const auto line = proto::read_line(connection.get(), steady_clock::now() + kLineIo);
  if (const auto* failure = std::get_if<proto::LineFailure>(&line);
      failure != nullptr && *failure != proto::LineFailure::kTooLong) {
    log_event({{"event", "client_gone"}, {"before", "request"}});
    return;
  }
  const auto* text = std::get_if<std::string>(&line);
  const std::string reply = text != nullptr
                                ? serve(*text)
                                : proto::envelope({},
                                                  proto::Error{
                                                      .code = proto::ErrorCode::kInvalidArgument,
                                                      .message = "the request line is too long",
                                                  })
                                      .dump();
  if (proto::write_line(connection.get(), reply, steady_clock::now() + kLineIo)) {
    // A CLI killed during a wait: nothing to release, the waiter registered nowhere (9.6).
    const json sent = json::parse(reply);
    log_event({
        {"event", "client_gone"},
        {"before", "reply"},
        {"command", sent.at("meta").at("command")},
    });
  }
}

void answer(const proto::UniqueFd& connection, Daemon& daemon, const proto::RuntimeDir& runtime,
            int wake_fd) {
  bool finished = false;
  exchange(connection, [&](std::string_view line) {
    std::string reply;
    // The thread boundary: an exception that escapes a request must not end the session.
    try {
      reply = daemon.serve_line(line);
    } catch (const std::exception& e) {
      log_event({{"event", "request_failed"}, {"message", e.what()}});
      const auto raw = proto::read_request_line(line);
      const auto* request = std::get_if<proto::RawRequest>(&raw);
      const proto::Meta meta{
          .command = request != nullptr
                         ? std::optional(
                               proto::kCommands.at(static_cast<std::size_t>(request->command)).name)
                         : std::nullopt,
          .session_id = std::nullopt,
          .now_ms = std::nullopt,
      };
      reply = proto::envelope(
                  meta, proto::Error{.code = proto::ErrorCode::kEngineError, .message = e.what()})
                  .dump(-1, ' ', false, json::error_handler_t::replace);
    }
    finished = daemon.finished();
    // Before the reply, so a start that follows it spawns a new daemon. The accept loop may have
    // ended and begun finishing the session already, while a stop drained.
    if (finished) {
      std::error_code ignored;
      std::filesystem::remove(runtime.socket, ignored);
    }
    return reply;
  });
  if (finished) {
    wake(wake_fd);
  }
}

struct Connection {
  // Set by the thread as it ends, read by the accept loop.
  std::atomic<bool> done{false};
  std::jthread thread;
};

// Stops a running session as `democue stop` with the default drain would.
void stop_for(std::string_view reason, Daemon& daemon) {
  const std::string reply = daemon.serve_line(proto::request_line(
      proto::RawRequest{.command = proto::Command::kStop, .session = std::nullopt, .flags = {}}));
  log_event({{"event", "self_stop"}, {"reason", reason}, {"reply", json::parse(reply)}});
}

void accept_one(int listen_fd, std::list<Connection>& connections, Daemon& daemon,
                const proto::RuntimeDir& runtime, int wake_fd) {
  const int fd = ::accept(listen_fd, nullptr, nullptr);
  if (fd < 0) {
    return;  // the client gave up between poll and accept
  }
  Connection& connection = connections.emplace_back();
  connection.thread = std::jthread([fd, &connection, &daemon, &runtime, wake_fd] {
    answer(proto::UniqueFd(fd), daemon, runtime, wake_fd);
    connection.done = true;
  });
}

std::optional<int> fd_flag(std::span<const std::string_view> args, std::string_view flag) {
  for (std::size_t i = 0; i + 1 < args.size(); i += 2) {
    int fd = -1;
    const char* last = std::to_address(args.subspan(i + 1).front().end());
    const auto [end, error] =
        std::from_chars(std::to_address(args.subspan(i + 1).front().begin()), last, fd);
    if (args.subspan(i).front() == flag && error == std::errc() && end == last && fd >= 0) {
      return fd;
    }
  }
  return std::nullopt;
}

}  // namespace

int serve(int listen_fd, int lock_fd, const proto::RuntimeDir& runtime, Daemon& daemon) {
  write_pid(lock_fd);
  std::array<int, 2> pipe_fds{};
  if (::pipe(pipe_fds.data()) != 0) {
    log_event({{"event", "no_wake_pipe"}, {"errno", errno}});
    return proto::kExitError;
  }
  const proto::UniqueFd wake_read(pipe_fds.at(0));
  const proto::UniqueFd wake_write(pipe_fds.at(1));
  for (const int fd : pipe_fds) {
    ::fcntl(fd, F_SETFL, O_NONBLOCK);  // NOLINT(cppcoreguidelines-pro-type-vararg): fcntl(2)
  }
  g_wake_fd = wake_write.get();
  g_signal = 0;  // an earlier serve in this process may have ended on a signal
  std::signal(SIGTERM, on_signal);
  std::signal(SIGINT, on_signal);
  std::list<Connection> connections;
  for (;;) {
    std::array<pollfd, 2> watched{{
        {.fd = listen_fd, .events = POLLIN, .revents = 0},
        {.fd = wake_read.get(), .events = POLLIN, .revents = 0},
    }};  // NOLINT(readability-trailing-comma): the outer braces are std::array's own aggregate
    ::poll(watched.data(), watched.size(), kAbandonCheckMs);
    std::array<char, kWakeDrainBytes> drained{};
    while (::read(wake_read.get(), drained.data(), drained.size()) > 0) {
    }
    if (g_signal != 0) {
      stop_for("signal", daemon);
      break;
    }
    if (daemon.finished()) {
      break;
    }
    if ((static_cast<unsigned>(watched.at(0).revents) & POLLIN) != 0) {
      accept_one(listen_fd, connections, daemon, runtime, wake_write.get());
    }
    connections.remove_if([](const Connection& c) { return c.done.load(); });
    if (daemon.abandoned(steady_clock::now())) {
      stop_for("abandoned", daemon);
      break;
    }
  }
  std::error_code ignored;
  std::filesystem::remove(runtime.socket, ignored);
  ::close(listen_fd);
  daemon.finish();      // closes the store, which ends every wait
  connections.clear();  // joins
  daemon.finish();      // a start that was loading models when the loop ended
  std::signal(SIGTERM, SIG_DFL);
  std::signal(SIGINT, SIG_DFL);
  g_wake_fd = -1;
  return proto::kExitOk;
}

void serve_connection(int fd, const proto::RuntimeDir& runtime, const Models& models) {
  exchange(proto::UniqueFd(fd),
           [&](std::string_view line) { return serve_analyze_line(line, models, runtime); });
}

int run_serve(std::span<const std::string_view> args, const ModelFiles& files,
              const LoadEngines& load) {
  const auto listen_fd = fd_flag(args, "--listen-fd");
  const auto lock_fd = fd_flag(args, "--lock-fd");
  const auto conn_fd = fd_flag(args, "--conn-fd");
  const bool listening = args.size() == 4 && listen_fd && lock_fd;
  if (!listening && (args.size() != 2 || !conn_fd)) {
    std::cerr << "usage: democued serve --listen-fd <fd> --lock-fd <fd> | --conn-fd <fd>\n";
    return proto::kExitArgument;
  }
  auto runtime = proto::runtime_dir();
  if (const auto* error = std::get_if<proto::Error>(&runtime)) {
    log_event({{"event", "no_runtime_dir"}, {"message", error->message}});
    return proto::kExitError;
  }
  if (!listening) {
    serve_connection(*conn_fd, std::get<proto::RuntimeDir>(runtime),
                     {.files = files, .load = load});
    return proto::kExitOk;
  }
  Daemon daemon({.files = files, .load = load}, std::get<proto::RuntimeDir>(runtime));
  return serve(*listen_fd, *lock_fd, std::get<proto::RuntimeDir>(runtime), daemon);
}

}  // namespace democue::daemon
