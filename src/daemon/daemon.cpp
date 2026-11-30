#include "daemon.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "check.h"
#include "democue/protocol/commands.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/state_store.h"
#include "observe.h"
#include "session.h"
#include "waits.h"

namespace democue::daemon {

namespace {

using json = nlohmann::ordered_json;
using proto::Command;
using proto::ErrorCode;
using std::chrono::steady_clock;

// Worker threads always end; the bound only keeps Engine::stop's wait arithmetic finite.
constexpr std::chrono::hours kFinishDrain{24};

proto::Meta meta_of(Command command, const Session* session) {
  return {
      .command = proto::kCommands.at(static_cast<std::size_t>(command)).name,
      .session_id = session != nullptr ? std::optional(session->id) : std::nullopt,
      .now_ms = session != nullptr ? std::optional(session->now_ms()) : std::nullopt,
  };
}

proto::Error already_running(const std::string& session_id) {
  return {
      .code = ErrorCode::kSessionAlreadyRunning,
      .message = "a session is already running; run democue stop first",
      .details = {{"session_id", session_id}},
  };
}

proto::Error shutting_down() {
  return {.code = ErrorCode::kEngineUnreachable, .message = "the daemon is shutting down"};
}

// The query commands; the waits answer once their wait ends.
proto::Reply handle(const proto::Request& request, Session& session) {
  if (const auto* args = std::get_if<proto::ObserveArgs>(&request.args)) {
    return observe(*args, session.engine->store(), session.now_ms(), session.wall);
  }
  if (const auto* args = std::get_if<proto::CheckArgs>(&request.args)) {
    return check(*args, session.live(), session.intents);
  }
  if (const auto* args = std::get_if<proto::WaitChangeArgs>(&request.args)) {
    return wait_change(*args, session.live());
  }
  if (const auto* args = std::get_if<proto::WaitSpeechEndArgs>(&request.args)) {
    return wait_speech_end(*args, session.live());
  }
  return proto::Error{
      .code = ErrorCode::kEngineError,
      .message = std::string(proto::kCommands.at(static_cast<std::size_t>(request.command)).name) +
                 " is not served by this daemon yet",
  };
}

std::string line_of(const proto::Meta& meta, const proto::Reply& reply) {
  return proto::envelope(meta, reply).dump(-1, ' ', false, json::error_handler_t::replace);
}

}  // namespace

Daemon::Daemon(Models models, proto::RuntimeDir runtime)
    : models_(std::move(models)), runtime_(std::move(runtime)) {}

// NOLINTNEXTLINE(bugprone-exception-escape): finish throws only bad_alloc, and then dying is right
Daemon::~Daemon() { finish(); }

std::string Daemon::serve_line(std::string_view line) {
  const auto received = steady_clock::now();
  const auto raw = proto::read_request_line(line);
  if (const auto* error = std::get_if<proto::Error>(&raw)) {
    return line_of({}, *error);
  }
  const auto& request_raw = std::get<proto::RawRequest>(raw);
  const auto parsed = proto::parse_request(request_raw);
  if (const auto* error = std::get_if<proto::Error>(&parsed)) {
    return line_of(meta_of(request_raw.command, nullptr), *error);
  }
  {
    const std::scoped_lock lock(mutex_);
    last_request_ = received;
  }
  const auto& request = std::get<proto::Request>(parsed);
  if (request.command == Command::kAnalyze) {
    // Beside a live session it would compete for the models and outlive stop
    // (daemon-cli-stage6.md).
    return line_of(meta_of(Command::kAnalyze, nullptr),
                   proto::Error{
                       .code = ErrorCode::kInvalidArgument,
                       .message = "analyze runs in a democued of its own; run democue analyze",
                   });
  }
  if (const auto* args = std::get_if<proto::StartArgs>(&request.args)) {
    // Answer before the CLI stops waiting for the reply.
    const auto timeout = proto::reply_timeout(request_raw);
    const auto [meta, reply] =
        start(*args, timeout ? received + *timeout : steady_clock::time_point::max());
    return line_of(meta, reply);
  }
  const auto [meta, reply] = request.command == Command::kStop ? stop(request) : query(request);
  return line_of(meta, reply);
}

Daemon::Reply Daemon::start(const proto::StartArgs& args, steady_clock::time_point deadline) {
  const proto::Meta meta = meta_of(Command::kStart, nullptr);
  std::filesystem::path log_dir;
  {
    const std::scoped_lock lock(mutex_);
    if (const auto* running = std::get_if<Running>(&state_)) {
      return {meta_of(Command::kStart, running->session), already_running(running->session->id)};
    }
    if (const auto* starting = std::get_if<Starting>(&state_)) {
      return {meta, already_running(starting->session_id)};
    }
    if (std::holds_alternative<Stopped>(state_)) {
      return {meta, shutting_down()};
    }
    const auto now =
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    auto made = create_log_dir(args.out, now, "s");
    if (auto* error = std::get_if<proto::Error>(&made)) {
      state_ = Stopped{};
      return {meta, std::move(*error)};
    }
    log_dir = std::get<std::filesystem::path>(std::move(made));
    state_ = Starting{.session_id = log_dir.filename().string()};
  }
  try {
    return started(start_session(args, log_dir, models_, runtime_, deadline));
  } catch (...) {
    // Leaves Starting as a failed start does, so the daemon ends; the connection answers.
    started(proto::Error{});
    throw;
  }
}

Daemon::Reply Daemon::started(std::variant<Started, proto::Error> result) {
  const std::scoped_lock lock(mutex_);
  const bool finishing = !std::holds_alternative<Starting>(state_);
  state_ = Stopped{};
  if (auto* error = std::get_if<proto::Error>(&result)) {
    return {meta_of(Command::kStart, nullptr), std::move(*error)};
  }
  auto& [session, data] = std::get<Started>(result);
  session_ = std::move(session);
  if (finishing) {  // stop or finish came while the models loaded; finish stops this session
    return {meta_of(Command::kStart, nullptr), shutting_down()};
  }
  state_ = Running{.session = session_.get()};
  input_watch_ = std::jthread([this, running = session_.get()] { watch_input(*running); });
  return {meta_of(Command::kStart, session_.get()), std::move(data)};
}

std::variant<Session*, proto::Error> Daemon::running(
    const std::optional<std::string>& session) const {
  const auto* running = std::get_if<Running>(&state_);
  if (running == nullptr) {
    return proto::Error{
        .code = ErrorCode::kSessionNotStarted,
        .message = "no session is running; run democue start",
    };
  }
  if (session && *session != running->session->id) {
    return proto::Error{
        .code = ErrorCode::kSessionNotStarted,
        .message = "session " + *session + " is not the running session",
        .details = {{"running_session_id", running->session->id}},
    };
  }
  return running->session;
}

Daemon::Reply Daemon::stop(const proto::Request& request) {
  Session* session = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    if (const auto* starting = std::get_if<Starting>(&state_);
        starting != nullptr &&
        request.session.value_or(starting->session_id) == starting->session_id) {
      // Answered now: the start may take longer than this stop's CLI waits (daemon-cli-stage6.md).
      proto::Error cancelled{
          .code = ErrorCode::kSessionNotStarted,
          .message = "session " + starting->session_id +
                     " had not finished starting; it is cancelled and stops once built",
          .details = {{"session_id", starting->session_id}},
      };
      state_ = Stopped{};
      return {meta_of(Command::kStop, nullptr), std::move(cancelled)};
    }
    auto found = running(request.session);
    if (auto* error = std::get_if<proto::Error>(&found)) {
      return {meta_of(Command::kStop, nullptr), std::move(*error)};
    }
    session = std::get<Session*>(found);
    state_ = Stopped{};
  }
  const std::chrono::milliseconds drain{std::get<proto::StopArgs>(request.args).drain_timeout_ms};
  proto::Reply reply = stop_session(*session, drain);
  return {meta_of(Command::kStop, session), std::move(reply)};
}

Daemon::Reply Daemon::query(const proto::Request& request) {
  Session* session = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    auto found = running(request.session);
    if (auto* error = std::get_if<proto::Error>(&found)) {
      return {meta_of(request.command, nullptr), std::move(*error)};
    }
    session = std::get<Session*>(found);
  }
  proto::Reply reply = handle(request, *session);
  // Read after the handler, so a failure that ended a wait is the answer too.
  if (auto error =
          session->engine->store().read([](const StoreState& s) { return s.engine_error; })) {
    reply = proto::Error{.code = ErrorCode::kEngineError, .message = *std::move(error)};
  }
  return {meta_of(request.command, session), std::move(reply)};
}

void Daemon::watch_input(Session& session) {
  session.engine->wait_input_end();
  const std::scoped_lock lock(mutex_);
  if (auto* running = std::get_if<Running>(&state_)) {
    running->input_ended = true;
  }
}

std::size_t Daemon::waiters() const {
  const std::scoped_lock lock(mutex_);
  return session_ != nullptr ? session_->engine->store().waiters() : 0;
}

bool Daemon::finished() const {
  const std::scoped_lock lock(mutex_);
  return std::holds_alternative<Stopped>(state_);
}

bool Daemon::abandoned(steady_clock::time_point now) const {
  const std::scoped_lock lock(mutex_);
  if (std::holds_alternative<Idle>(state_)) {
    return now - spawned_ >= kIdleExit;
  }
  const auto* running = std::get_if<Running>(&state_);
  return running != nullptr && running->input_ended && now - last_request_ >= kForgottenAfter;
}

void Daemon::finish() {
  Session* session = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    state_ = Stopped{};
    session = session_.get();
  }
  if (session != nullptr) {
    // Waits for a stop request still draining; then the same summary or the same worker error.
    const proto::Reply reply = stop_session(*session, kFinishDrain);
    if (const auto* error = std::get_if<proto::Error>(&reply)) {
      const json event{
          {"event", "engine_error"},
          {"session_id", session->id},
          {"message", error->message},
      };
      std::cerr << event.dump(-1, ' ', false, json::error_handler_t::replace) << '\n';
    }
  }
  if (input_watch_.joinable()) {
    input_watch_.join();
  }
}

}  // namespace democue::daemon
