#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include "democue/protocol/time.h"
#include "democue/session_clock.h"
#include "democue/state_store.h"

namespace democue::daemon {

// What the query handlers read of a running session (design.md 5.7, 5.10).
// NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members,misc-non-private-member-variables-in-classes):
// a view built per request, which never outlives the session it reads
struct Live {
  const StateStore& store;
  const SessionClock& clock;
  proto::WallClock wall;  // its speed maps session time to media time

  [[nodiscard]] std::int64_t now_ms() const;  // media time: the clock's time times the speed
};
// NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members,misc-non-private-member-variables-in-classes)

// A <time> argument as media time.
std::int64_t media_ms(const proto::TimeArg& time, const proto::WallClock& wall);

// An evaluation's answer while its condition does not hold: evaluate again at media time `at_ms`
// even if the store does not change; nullopt waits for a change only.
struct Recheck {
  std::optional<std::int64_t> at_ms;
};

// When the wait after an evaluation at media time `now_ms` ends: the deadline, or the recheck time
// at the session's speed when that comes first.
std::chrono::steady_clock::time_point wake_at(const Live& live, const Recheck& recheck,
                                              std::int64_t now_ms,
                                              std::chrono::steady_clock::time_point deadline);

// The one read-then-wait loop (daemon-cli-stage6.md). Each turn copies project(state) and the
// version under the shared lock, evaluates eval(copy, now_ms) outside it, then waits for a store
// change until the deadline or the recheck time. Returns eval's result, or nullopt once the
// deadline has passed or the store has closed without one. The waiter registers nowhere, so a
// client that has gone leaves nothing to clean up.
template <class Project, class Eval>
auto await(const Live& live, Project project, Eval eval,
           std::chrono::steady_clock::time_point deadline) {
  using View = std::invoke_result_t<Project, const StoreState&>;
  using Step = std::invoke_result_t<Eval, const View&, std::int64_t>;
  using Result = std::variant_alternative_t<0, Step>;
  for (;;) {
    auto [version, closed, view] = live.store.read(
        [&](const StoreState& s) { return std::tuple(s.version, s.closed, project(s)); });
    const std::int64_t now_ms = live.now_ms();
    Step step = eval(std::as_const(view), now_ms);
    if (auto* done = std::get_if<Result>(&step)) {
      return std::optional<Result>(std::move(*done));
    }
    if (closed || std::chrono::steady_clock::now() >= deadline) {
      return std::optional<Result>();
    }
    live.store.wait_change(version, wake_at(live, std::get<Recheck>(step), now_ms, deadline));
  }
}

}  // namespace democue::daemon
