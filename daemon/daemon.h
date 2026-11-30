#pragma once

#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>

#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "session.h"

namespace democue::daemon {

// No start this long after the CLI spawned the daemon: the CLI died before sending it.
inline constexpr std::chrono::seconds kIdleExit{30};
// No request this long after the inputs ended: the agent forgot the session. A provisional value of
// its own (daemon-cli-stage6.md); it equals the memory retention only by chance.
inline constexpr std::chrono::seconds kForgottenAfter{600};

// The process's one session (D-23): Idle until start, Starting while the models load, Running,
// and Stopped after stop or a failed start, which ends the process. A stop while Starting cancels
// the start.
class Daemon {
 public:
  Daemon(Models models, proto::RuntimeDir runtime);
  Daemon(const Daemon&) = delete;
  Daemon& operator=(const Daemon&) = delete;
  Daemon(Daemon&&) = delete;
  Daemon& operator=(Daemon&&) = delete;
  ~Daemon();

  // One request line in, one envelope line out (design.md 9.6). Throws only what escapes a
  // handler unexpectedly; a start that throws leaves the daemon Stopped.
  std::string serve_line(std::string_view line);

  // Requests waiting on the session's store now, for tests that must know a wait is parked.
  [[nodiscard]] std::size_t waiters() const;

  // Stopped: the server stops accepting and exits.
  [[nodiscard]] bool finished() const;

  // Idle kIdleExit after construction, or a forgotten session: its inputs have ended and no
  // request came for kForgottenAfter.
  [[nodiscard]] bool abandoned(std::chrono::steady_clock::time_point now) const;

  // The process's last step: stops a session still running, completes a drain stop cut short
  // and writes summary.json. Safe to call again.
  void finish();

 private:
  struct Idle {};
  struct Starting {
    std::string session_id;
  };
  struct Running {
    Session* session;
    bool input_ended = false;
  };
  struct Stopped {};
  using Reply = std::pair<proto::Meta, proto::Reply>;

  Reply start(const proto::StartArgs& args, std::chrono::steady_clock::time_point deadline);
  Reply started(std::variant<Started, proto::Error> result);
  Reply stop(const proto::Request& request);
  Reply query(const proto::Request& request);
  // The running session, which `session` must name when given. The caller holds mutex_.
  std::variant<Session*, proto::Error> running(const std::optional<std::string>& session) const;
  void watch_input(Session& session);

  Models models_;
  proto::RuntimeDir runtime_;
  std::chrono::steady_clock::time_point spawned_ = std::chrono::steady_clock::now();
  // Guards state_, session_ and last_request_: start and stop may arrive on two connections.
  mutable std::mutex mutex_;
  std::variant<Idle, Starting, Running, Stopped> state_;
  // Set by start and kept until the daemon ends, after every connection thread: a query may
  // still read it while stop runs.
  std::unique_ptr<Session> session_;
  std::chrono::steady_clock::time_point last_request_ = spawned_;
  std::jthread input_watch_;  // joined by finish, once the engine is stopped
};

}  // namespace democue::daemon
