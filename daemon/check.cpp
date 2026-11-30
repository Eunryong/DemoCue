#include "check.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/align.h"
#include "democue/compare/normalize.h"
#include "democue/compare/report.h"
#include "democue/compare/wire.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/session_log.h"
#include "democue/state_store.h"
#include "live.h"

namespace democue::daemon {

namespace {

using json = nlohmann::ordered_json;

// design.md 8.5: an intent spans at most 60 s.
constexpr std::int64_t kMaxIntentMs = 60'000;

// Indexed by proto::Hint; both list design.md 8.5's hints in the same order.
constexpr std::array<compare::Hint, 3> kHints{
    compare::Hint::kAuto,
    compare::Hint::kScreen,
    compare::Hint::kNone,
};

// Indexed by compare::Maturity.
constexpr std::array<std::string_view, 3> kStatus{"final", "pending", "no_speech"};

struct Window {
  std::int64_t from_ms = 0;
  std::int64_t to_ms = 0;
};

// design.md 7.2's comparison window; an open end is now, as comparison 1 reads it.
Window window_of(const compare::TimedIntent& intent, std::int64_t now_ms) {
  const std::int64_t end = intent.t_end_ms.value_or(std::max(intent.t_start_ms, now_ms));
  return {
      .from_ms = intent.t_start_ms - compare::kIntentLeadMs,
      .to_ms = end + compare::kIntentLateMs,
  };
}

std::optional<proto::Error> span_error(std::int64_t t0, std::optional<std::int64_t> t1) {
  if (!t1 || (*t1 >= t0 && *t1 - t0 <= kMaxIntentMs)) {
    return std::nullopt;
  }
  return proto::Error{
      .code = proto::ErrorCode::kInvalidArgument,
      .message = *t1 < t0 ? "--end is before --start" : "--start to --end is longer than 60 s",
      .details = {{"flags", {"--start", "--end"}}, {"t_start_ms", t0}, {"t_end_ms", *t1}},
  };
}

// What a verdict reads of the store, copied under its lock.
struct Seen {
  LiveSnapshot live;
  bool speech_open = false;  // VAD speaking, or a partial without its final
};

Seen seen(const StoreState& state) {
  return {
      .live = live_snapshot(state),
      .speech_open = state.speech.speaking || state.speech.partial.has_value(),
  };
}

struct Verdict {
  Seen seen;
  compare::Report report;
  std::size_t index = 0;  // the intent's check in report.checks
  compare::CheckStatus status;
};

Verdict verdict(const Seen& s, const IntentBook::Registered& registered, std::int64_t now_ms) {
  Verdict v{.seen = s, .report = {}, .index = 0, .status = {}};
  v.report = compare::analyze(v.seen.live.snapshot,
                              compare::TimedIntents{.intents = registered.near, .now_ms = now_ms},
                              compare::kThresholds);
  const auto it = std::ranges::find_if(v.report.checks, [&](const compare::NarrationCheck& c) {
    const auto* timing = std::get_if<compare::IntentTiming>(&c.speech->unit);
    return timing != nullptr && timing->intent_id == registered.intent.intent_id;
  });
  assert(it != v.report.checks.end());  // analyze gives every intent unit a check
  v.index = static_cast<std::size_t>(std::distance(v.report.checks.begin(), it));
  v.status = compare::check_status(v.seen.live.snapshot, registered.intent, *it,
                                   {
                                       .now_ms = now_ms,
                                       .speech_open = v.seen.speech_open,
                                       .ocr_pending_scenes = v.seen.live.ocr_pending_scenes,
                                   },
                                   compare::kThresholds);
  return v;
}

json reply(const Verdict& v, const IntentBook::Registered& registered, const Live& live) {
  const auto& retry = v.status.retry_after_ms;
  // In wall time, as the agent waits.
  const json retry_wall =
      retry ? json(std::llround(std::ceil(static_cast<double>(*retry) / live.wall.speed))) : json();
  json data{
      {"check_id", registered.check_id},
      {"intent_id", registered.intent.intent_id},
      {"status", kStatus.at(static_cast<std::size_t>(v.status.maturity))},
      {"retry_after_ms", retry_wall},
  };
  data.update(compare::check_data(v.report.checks.at(v.index), v.seen.live.snapshot,
                                  v.report.findings, compare::kThresholds, live.wall));
  return data;
}

}  // namespace

IntentBook::IntentBook(SessionLog& log) : log_(log) {}

std::optional<IntentBook::Registered> IntentBook::register_check(const compare::TimedIntent& asked,
                                                                 std::int64_t now_ms) {
  const std::string key = compare::normalize_text(asked.text);
  const std::scoped_lock lock(mutex_);
  auto it = std::ranges::find_if(entries_, [&](const Entry& e) {
    return e.key == key && e.intent.t_start_ms == asked.t_start_ms;
  });
  if (it == entries_.end()) {
    compare::TimedIntent intent = asked;
    intent.intent_id = std::ssize(entries_) + 1;
    if (!log_.record(intent)) {
      return std::nullopt;
    }
    it = entries_.insert(entries_.end(), {.key = key, .intent = std::move(intent)});
  } else if ((asked.t_end_ms && asked.t_end_ms != it->intent.t_end_ms) ||
             asked.hint != it->intent.hint) {
    compare::TimedIntent updated = it->intent;
    updated.t_end_ms = asked.t_end_ms ? asked.t_end_ms : updated.t_end_ms;
    updated.hint = asked.hint;
    if (!log_.record(updated)) {
      return std::nullopt;
    }
    it->intent = std::move(updated);
  }
  Registered out{.intent = it->intent, .check_id = ++checks_, .near = {}};
  const Window mine = window_of(out.intent, now_ms);
  for (const Entry& e : entries_) {
    const Window theirs = window_of(e.intent, now_ms);
    if (theirs.from_ms <= mine.to_ms && mine.from_ms <= theirs.to_ms) {
      out.near.push_back(e.intent);
    }
  }
  return out;
}

std::int64_t IntentBook::checks() const {
  const std::scoped_lock lock(mutex_);
  return checks_;
}

proto::Reply check(const proto::CheckArgs& args, const Live& live, IntentBook& intents) {
  const std::int64_t t0 = media_ms(args.start, live.wall);
  const auto t1 = args.end ? std::optional(media_ms(*args.end, live.wall)) : std::nullopt;
  if (auto error = span_error(t0, t1)) {
    return *std::move(error);
  }
  const std::int64_t retained_from =
      live.store.read([](const StoreState& s) { return s.retained_from_ms; });
  // Media before 0 was never there to keep.
  if (std::max<std::int64_t>(0, t0 - compare::kIntentLeadMs) < retained_from) {
    return proto::Error{
        .code = proto::ErrorCode::kRangeEvicted,
        .message = "--start is older than what memory keeps; democue report reads the log",
        .details = {{"retained_from_ms", retained_from}},
    };
  }
  const std::optional<IntentBook::Registered> registered = intents.register_check(
      {
          .intent_id = 0,
          .text = args.text,
          .t_start_ms = t0,
          .t_end_ms = t1,
          .hint = kHints.at(static_cast<std::size_t>(args.hint)),
      },
      live.now_ms());
  if (!registered) {
    return proto::Error{
        .code = proto::ErrorCode::kSessionNotStarted,
        .message =
            "the session log refused the intent: the session is stopping or its intent queue is "
            "full; this check was not kept",
    };
  }
  // The last verdict is the answer, final or not once --wait-final-ms has passed.
  std::optional<Verdict> last;
  await(
      live, seen,
      [&](const Seen& s, std::int64_t now_ms) -> std::variant<bool, Recheck> {
        last = verdict(s, *registered, now_ms);
        if (last->status.maturity != compare::Maturity::kPending) {
          return true;
        }
        assert(last->status.retry_after_ms.has_value());  // check_status sets it when pending
        return Recheck{.at_ms = now_ms + *last->status.retry_after_ms};
      },
      std::chrono::steady_clock::now() + std::chrono::milliseconds{args.wait_final_ms});
  assert(last.has_value());  // await evaluates at least once
  return reply(*last, *registered, live);
}

}  // namespace democue::daemon
