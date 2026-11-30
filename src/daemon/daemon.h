#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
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

// The process's one session (D-23): Idle until start, Starting while the models load, Running,
// and Stopped after stop or a failed start, which ends the process. A stop while Starting cancels
// the start. Nothing else ends it: a daemon with no requests, idle or with ended inputs, stays up
// until the agent stops it, and the next start reuses an idle one (owner decision 2026-11-30).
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

  // Runs `wake` whenever the daemon becomes Stopped, so the accept loop ends while a stop may still
  // drain. `wake` must not block or take the daemon's lock. Set before serving, cleared after.
  void on_stopped(std::function<void()> wake);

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
  };
  struct Stopped {};
  using Reply = std::pair<proto::Meta, proto::Reply>;

  Reply start(const proto::StartArgs& args, std::chrono::steady_clock::time_point deadline);
  Reply started(std::variant<Started, proto::Error> result);
  Reply stop(const proto::Request& request);
  Reply query(const proto::Request& request);
  // The running session, which `session` must name when given. The caller holds mutex_.
  std::variant<Session*, proto::Error> running(const std::optional<std::string>& session) const;
  // Every way into Stopped goes through here, so none of them leaves the accept loop asleep. The
  // caller holds mutex_.
  void stop_now();

  Models models_;
  proto::RuntimeDir runtime_;
  // Guards state_ and session_: start and stop may arrive on two connections.
  mutable std::mutex mutex_;
  std::variant<Idle, Starting, Running, Stopped> state_;
  // Set by start and kept until the daemon ends, after every connection thread: a query may
  // still read it while stop runs.
  std::unique_ptr<Session> session_;
  std::function<void()> on_stopped_;
};

}  // namespace democue::daemon
