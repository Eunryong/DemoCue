#include "waits.h"

#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/screen_view.h"
#include "democue/compare/snapshot.h"
#include "democue/compare/wire.h"
#include "democue/protocol/commands.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/shared/log_names.h"
#include "democue/shared/wire_name.h"
#include "democue/speech.h"
#include "democue/state_store.h"
#include "democue/vision.h"
#include "live.h"
#include "observe.h"

namespace democue::daemon {

namespace {

using json = nlohmann::ordered_json;
using std::chrono::steady_clock;

// Draft: enough of the screen for the agent to tell where the session is.
constexpr std::size_t kLastObservedTexts = 8;

// Indexed by proto::MatchMode; both list design.md 8.6's modes in the same order.
constexpr std::array<compare::TextMatchMode, 4> kMatchModes{
    compare::TextMatchMode::kContains,
    compare::TextMatchMode::kExact,
    compare::TextMatchMode::kRegex,
    compare::TextMatchMode::kFuzzy,
};

// start_session returns once the first scene is in the store, and retention keeps the current one.
LiveScene current_scene(const StoreState& state) {
  assert(!state.scenes.empty());
  return state.scenes.back();
}

std::optional<compare::ScreenView> view_of(const LiveScene& scene) {
  const auto* ocr = std::get_if<compare::OcrResult>(&scene.ocr);
  if (ocr == nullptr) {
    return std::nullopt;
  }
  return compare::view_screen(scene.scene_id, *ocr, compare::kThresholds);
}

std::optional<compare::Box> box_of(const std::optional<proto::BBox>& b) {
  if (!b) {
    return std::nullopt;
  }
  return compare::Box{
      .x = static_cast<int>(b->x),
      .y = static_cast<int>(b->y),
      .w = static_cast<int>(b->w),
      .h = static_cast<int>(b->h),
  };
}

struct Satisfied {
  std::int64_t at_ms = 0;
  std::int64_t scene_id = 0;
  std::optional<compare::TextMatch> match;  // --text-appears only
};
using Step = std::variant<Satisfied, Recheck>;

// OCR decides both text conditions, so neither holds before the scene's OCR is ready (8.6).
Step text_appears(const proto::TextAppears& c, const LiveScene& scene, std::int64_t now_ms) {
  const auto view = view_of(scene);
  if (!view) {
    return Recheck{};
  }
  auto match =
      compare::find_text(*view, {
                                    .text = c.text,
                                    .mode = kMatchModes.at(static_cast<std::size_t>(c.match)),
                                    .min_similarity = c.min_similarity,
                                    .region = box_of(c.region),
                                    .include_subtitles = false,
                                });
  if (!match) {
    return Recheck{};
  }
  return Satisfied{.at_ms = now_ms, .scene_id = scene.scene_id, .match = std::move(match)};
}

Step text_disappears(const proto::TextDisappears& c, const LiveScene& scene, std::int64_t now_ms) {
  const auto view = view_of(scene);
  const compare::TextQuery query{
      .text = c.text,
      .mode = compare::TextMatchMode::kFuzzy,
      .min_similarity = compare::kDefaultMinSimilarity,
      .region = box_of(c.region),
      .include_subtitles = false,
  };
  if (!view || compare::find_text(*view, query)) {
    return Recheck{};
  }
  return Satisfied{.at_ms = now_ms, .scene_id = scene.scene_id, .match = std::nullopt};
}

// Still since stable_ms before the stable event (vision.h); wakes when for_ms of it has passed.
Step stable(const proto::Stable& c, const LiveScene& scene, std::int64_t now_ms) {
  if (!scene.stable) {
    return Recheck{};
  }
  const std::int64_t due_ms = scene.stable->t_ms - kSceneThresholds.stable_ms + c.for_ms;
  if (now_ms < due_ms) {
    return Recheck{.at_ms = due_ms};
  }
  if (c.require_ocr && !std::holds_alternative<compare::OcrResult>(scene.ocr)) {
    return Recheck{};
  }
  return Satisfied{.at_ms = now_ms, .scene_id = scene.scene_id, .match = std::nullopt};
}

// `start_scene` is the scene current at the call. The engine detects no change regions yet, so a
// region change is a scene that started after the call (provisional, schemas/wait-change.json).
Step evaluate(const proto::Condition& condition, std::int64_t start_scene, const LiveScene& scene,
              std::int64_t now_ms) {
  const auto newer_than = [&](std::int64_t scene_id) -> Step {
    if (scene.scene_id <= scene_id) {
      return Recheck{};
    }
    return Satisfied{.at_ms = now_ms, .scene_id = scene.scene_id, .match = std::nullopt};
  };
  return std::visit(
      [&]<class C>(const C& c) -> Step {
        if constexpr (std::is_same_v<C, proto::TextAppears>) {
          return text_appears(c, scene, now_ms);
        } else if constexpr (std::is_same_v<C, proto::TextDisappears>) {
          return text_disappears(c, scene, now_ms);
        } else if constexpr (std::is_same_v<C, proto::SceneChange>) {
          return newer_than(c.after_scene.value_or(start_scene));
        } else if constexpr (std::is_same_v<C, proto::RegionChange>) {
          return newer_than(start_scene);
        } else {
          return stable(c, scene, now_ms);
        }
      },
      condition);
}

json matched_json(const std::optional<compare::TextMatch>& match, std::int64_t scene_id) {
  if (!match) {
    return nullptr;
  }
  return {
      {"block_id", std::to_string(scene_id) + ':' + std::to_string(match->block)},
      {"text", match->text},
      {"similarity", match->similarity},
      {"bbox", {match->box.x, match->box.y, match->box.w, match->box.h}},
  };
}

json last_observed_json(const LiveScene& scene) {
  const auto view = view_of(scene);
  std::vector<std::string> texts;
  if (view) {
    texts = compare::top_text(*view, kLastObservedTexts);
  }
  return {
      {"scene_id", scene.scene_id},
      {"ocr_status", ocr_status(scene)},
      {"top_text", texts},
  };
}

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

// The utterance in progress at the call: still voiced, or voiced and not yet final. Later speech
// is not waited for, or continuous narration would never end the wait (8.7 "현재 발화").
std::optional<std::int64_t> open_utterance(const SpeechState& speech) {
  if (speech.speaking || speech.last_final_id < speech.last_started_id) {
    return speech.last_started_id;
  }
  return std::nullopt;
}

bool utterance_ended(const SpeechState& speech, std::int64_t id, bool require_final) {
  if (require_final) {
    return speech.last_final_id >= id;
  }
  return !speech.speaking || speech.last_started_id > id;
}

json utterance_json(const std::optional<Utterance>& u, const proto::WallClock& wall) {
  if (!u) {
    return nullptr;
  }
  json latency;  // null until the final pass has timed it
  if (u->final && u->final->asr_latency_ms) {
    latency = *u->final->asr_latency_ms;
  }
  return {
      {"utterance_id", u->utterance_id},
      {"text", u->text},
      {"start", compare::timestamp(u->t_start_ms, wall)},
      {"end", compare::timestamp(u->t_end_ms, wall)},
      {"status", wire_name(u->final ? UtteranceStatus::kFinal : UtteranceStatus::kPartial)},
      {"asr_latency_ms", latency},
  };
}

}  // namespace

proto::Reply wait_change(const proto::WaitChangeArgs& args, const Live& live) {
  const auto called = steady_clock::now();
  const std::int64_t start_scene =
      live.store.read([](const StoreState& s) { return current_scene(s).scene_id; });
  const auto satisfied = await(
      live, current_scene,
      [&](const LiveScene& scene, std::int64_t now_ms) {
        return evaluate(args.condition, start_scene, scene, now_ms);
      },
      called + std::chrono::milliseconds{args.timeout_ms});
  if (satisfied) {
    return json{
        {"satisfied", true},
        {"elapsed_ms", elapsed_ms(called)},
        {"at", compare::timestamp(satisfied->at_ms, live.wall)},
        {"scene_id", satisfied->scene_id},
        {"matched", matched_json(satisfied->match, satisfied->scene_id)},
        {"last_observed", nullptr},
    };
  }
  const LiveScene scene = live.store.read(current_scene);
  return json{
      {"satisfied", false},
      {"elapsed_ms", elapsed_ms(called)},
      {"at", compare::timestamp(live.now_ms(), live.wall)},
      {"scene_id", scene.scene_id},
      {"matched", nullptr},
      {"last_observed", last_observed_json(scene)},
  };
}

proto::Reply wait_speech_end(const proto::WaitSpeechEndArgs& args, const Live& live) {
  const auto called = steady_clock::now();
  const SpeechState at_call = live.store.read([](const StoreState& s) { return s.speech; });
  const std::optional<std::int64_t> open = open_utterance(at_call);
  const bool was_speaking = open && !utterance_ended(at_call, *open, args.require_final);
  const auto ended = await(
      live, heard,
      [&](const Heard& h, std::int64_t /*now_ms*/) -> std::variant<Heard, Recheck> {
        if (!open || utterance_ended(h.speech, *open, args.require_final)) {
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
