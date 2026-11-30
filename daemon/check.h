#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "democue/compare/report.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "democue/session_log.h"
#include "live.h"

namespace democue::daemon {

// The session's intents and check ids (design.md 6.5, 8.5), shared by concurrent check requests.
class IntentBook {
 public:
  explicit IntentBook(SessionLog& log);

  struct Registered {
    compare::TimedIntent intent;
    std::int64_t check_id = 0;
    // This intent and the ones whose 7.2 windows overlap it at now: analyze needs them for overlap.
    std::vector<compare::TimedIntent> near;
  };

  // `asked` without its id. The same normalized text and start is the same intent: a given end or
  // another hint updates it. Journals the intent only when it is new or changed, so a polled check
  // adds no report unit. nullopt, changing nothing, when the log refuses the intent.
  std::optional<Registered> register_check(const compare::TimedIntent& asked, std::int64_t now_ms);

  // The check calls so far (design.md 8.3 counts.checks).
  [[nodiscard]] std::int64_t checks() const;

 private:
  struct Entry {
    std::string key;  // compare::normalize_text of the text
    compare::TimedIntent intent;
  };

  SessionLog& log_;
  // Guards entries_ and checks_, and keeps the journal in the order of the ids.
  mutable std::mutex mutex_;
  std::vector<Entry> entries_;  // by intent_id, from 1
  std::int64_t checks_ = 0;
};

// design.md 8.5: registers the intent and answers analyze's verdict for it over the live session,
// waiting up to --wait-final-ms for a final status; data matches schemas/check.json.
proto::Reply check(const proto::CheckArgs& args, const Live& live, IntentBook& intents);

}  // namespace democue::daemon
