#include "waits.h"

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <variant>

#include "democue/compare/wire.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/speech.h"
#include "democue/state_store.h"
#include "live.h"

namespace democue::daemon {

namespace {

using json = nlohmann::ordered_json;
using std::chrono::steady_clock;

std::int64_t elapsed_ms(steady_clock::time_point since) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(steady_clock::now() - since).count();
}

struct Heard {
  SpeechState speech;
  std::optional<Utterance> last_final;
};

Heard heard(const StoreState& state) {
  return {
      .speech = state.speech,
      .last_final = state.finals.empty() ? std::nullopt : std::optional(state.finals.back()),
  };
}

bool speech_ended(const SpeechState& speech, bool require_final) {
  return !speech.speaking && (!require_final || speech.last_final_id >= speech.last_started_id);
}

json utterance_json(const std::optional<Utterance>& u, const proto::WallClock& wall) {
  if (!u) {
    return nullptr;
  }
  const auto latency = u->final ? u->final->asr_latency_ms : std::nullopt;
  return {
      {"utterance_id", u->utterance_id},
      {"text", u->text},
      {"start", compare::timestamp(u->t_start_ms, wall)},
      {"end", compare::timestamp(u->t_end_ms, wall)},
      {"status", u->final ? "final" : "partial"},
      {"asr_latency_ms", latency ? json(*latency) : json()},
  };
}

}  // namespace

proto::Reply wait_speech_end(const proto::WaitSpeechEndArgs& args, const Live& live) {
  const auto called = steady_clock::now();
  const bool was_speaking = !speech_ended(
      live.store.read([](const StoreState& s) { return s.speech; }), args.require_final);
  const auto ended = await(
      live, heard,
      [&](const Heard& h, std::int64_t /*now_ms*/) -> std::variant<Heard, Recheck> {
        if (speech_ended(h.speech, args.require_final)) {
          return h;
        }
        return Recheck{};
      },
      called + std::chrono::milliseconds{args.timeout_ms});
  const Heard last = ended ? *ended : live.store.read(heard);
  // Under --no-require-final the utterance still being decoded is newer than the last final.
  const auto& utterance =
      !args.require_final && last.speech.partial ? last.speech.partial : last.last_final;
  return json{
      {"ended", ended.has_value()},
      {"was_speaking", was_speaking},
      {"elapsed_ms", elapsed_ms(called)},
      {"utterance", utterance_json(utterance, live.wall)},
  };
}

}  // namespace democue::daemon
