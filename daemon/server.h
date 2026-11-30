#pragma once

#include <span>
#include <string_view>

#include "daemon.h"
#include "democue/protocol/runtime.h"
#include "models.h"
#include "session.h"

namespace democue::daemon {

// The accept loop of `democued serve` (design.md 9.6, daemon-cli-stage6.md). `listen_fd` is the
// socket the CLI bound and `lock_fd` the lock it holds; the pid goes into the lock file. Each
// connection gets a thread that answers one line. Ends once the session has stopped, on SIGTERM or
// SIGINT (a stop with the default drain), or when the daemon is abandoned; then removes the socket,
// finishes the session and joins every connection. Returns the exit code.
int serve(int listen_fd, int lock_fd, const proto::RuntimeDir& runtime, Daemon& daemon);

// `serve --conn-fd <fd>` (daemon-cli-stage6.md): answers the one request on the connected
// socket `fd`, which only analyze may be, and closes it. It takes no lock, so an analysis never
// contends with a live session's daemon.
void serve_connection(int fd, const proto::RuntimeDir& runtime, const Models& models);

// `serve --listen-fd <fd> --lock-fd <fd>` or `serve --conn-fd <fd>`, for democued and the test
// daemon.
int run_serve(std::span<const std::string_view> args, const ModelFiles& files,
              const LoadEngines& load);

}  // namespace democue::daemon
