#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <variant>

#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/compare/screen_view.h"
#include "democue/compare/snapshot.h"
#include "democue/compare/wire.h"
#include "democue/protocol/time.h"
#include "democue/shared/report_names.h"
#include "democue/shared/wire_name.h"

namespace democue::compare {

// The wire names of design.md 8.5 not_comparable_reason; no_ocr is stage 5's (report.h).
NLOHMANN_JSON_SERIALIZE_ENUM(NotComparable,
                             {
                                 {NotComparable::kIntroHint, "intro_hint"},
                                 {NotComparable::kNoContentTerms, "no_content_terms"},
                                 {NotComparable::kNoScreenText, "no_screen_text"},
                                 {NotComparable::kNoOcr, "no_ocr"},
                             })

namespace {

using json = nlohmann::ordered_json;

constexpr std::size_t kSceneTopTexts = 20;  // design.md 8.5 scenes[].top_text maxItems

template <class T>
json or_null(const std::optional<T>& value) {
  return value ? json(*value) : json(nullptr);
}

json timestamp_or_null(const std::optional<std::int64_t>& t_ms,
                       const std::optional<proto::WallClock>& wall) {
  return t_ms ? timestamp(*t_ms, wall) : json(nullptr);
}

json diff_json(const WordDiff& d) {
  return {
      {"op", wire_name(d.kind)},
      {"intended", d.kind == DiffKind::kInserted ? json(nullptr) : json(d.intended)},
      {"heard", d.kind == DiffKind::kMissing ? json(nullptr) : json(d.heard)},
      {"t_ms", d.t_ms},
  };
}

// Script lines have no intended time, so no delay or overlap (6.6 timing_basis none).
json speech_json(const NarrationCheck& check, const SpeechCheck& speech,
                 const std::optional<proto::WallClock>& wall) {
  const auto* timing = std::get_if<IntentTiming>(&speech.unit);
  json overlap = nullptr;
  if (timing != nullptr && timing->overlap) {
    overlap = {
        {"with_utterance_id", timing->overlap->with_utterance_id},
        {"overlap_ms", timing->overlap->overlap_ms},
    };
  }
  json diffs = json::array();
  for (const WordDiff& d : speech.alignment.diffs) {
    if (d.kind != DiffKind::kMatch) {
      diffs.push_back(diff_json(d));
    }
  }
  return {
      {"heard_text", check.heard ? json(check.heard->text) : json(nullptr)},
      {"actual_start", timestamp_or_null(speech.alignment.actual_start_ms, wall)},
      {"actual_end", timestamp_or_null(speech.alignment.actual_end_ms, wall)},
      {"delay_ms", timing != nullptr ? or_null(timing->delay_ms) : json(nullptr)},
      {"overlap", overlap},
      {"word_diffs", diffs},
      {"coverage", speech.alignment.coverage},
      {"wer", speech.alignment.wer},
      {"fidelity_ok", speech.ok},
  };
}

struct Window {
  std::int64_t t0_ms = 0;
  std::int64_t t1_ms = 0;
};

// Comparison 2 matches each term within window_ms of when it was heard (compare-stage5.md
// "비교 ② 창"), so the heard span widened by window_ms on both sides holds every scene it read.
std::optional<Window> window_of(const NarrationCheck& check, const Thresholds& thresholds) {
  if (!check.heard) {
    return std::nullopt;
  }
  return Window{
      .t0_ms = check.heard->t_start_ms - thresholds.window_ms,
      .t1_ms = check.heard->t_end_ms + thresholds.window_ms,
  };
}

bool in_window(const Scene& scene, const std::optional<Window>& window) {
  return window && scene.t_start_ms < window->t1_ms && scene.t_end_ms > window->t0_ms;
}

json scene_json(const Scene& scene, const Thresholds& thresholds) {
  const auto* ocr = std::get_if<OcrResult>(&scene.ocr);
  return {
      {"scene_id", scene.scene_id},
      {"t_start_ms", scene.t_start_ms},
      {"t_end_ms", scene.t_end_ms},
      {
          "top_text",
          ocr != nullptr
              ? json(top_text(view_screen(scene.scene_id, *ocr, thresholds), kSceneTopTexts))
              : json::array(),
      },
  };
}

json terms_json(const SyncScore& sync, json& unmatched, json& pictures) {
  json matched = json::array();
  for (const TermEvidence& term : sync.terms) {
    if (term.picture) {
      const Box& b = term.picture->picture.box;
      pictures.push_back(json{
          {"term", term.term},
          {"scene_id", term.picture->scene_id},
          {"class", term.picture->picture.cls},
          {"score", term.picture->picture.score},
          {"box", {b.x, b.y, b.w, b.h}},
      });
      continue;
    }
    if (!term.match) {
      unmatched.push_back(term.term);
      continue;
    }
    matched.push_back(json{
        {"term", term.term},
        {"block_id", std::format("{}:{}", term.match->scene_id, term.match->block)},
        {"ocr_text", term.match->ocr_text},
        {"similarity", term.match->similarity},
    });
  }
  return matched;
}

json screen_json(const NarrationCheck& check, const Snapshot& snapshot,
                 const Thresholds& thresholds) {
  const std::optional<Window> window = window_of(check, thresholds);
  json scenes = json::array();
  for (const Scene& scene : snapshot.scenes) {
    if (in_window(scene, window)) {
      scenes.push_back(scene_json(scene, thresholds));
    }
  }
  const SyncScore* sync = scored(check.screen);
  const bool comparable = std::holds_alternative<SyncScore>(check.screen);
  json unmatched = json::array();
  json pictures = json::array();
  const json matched = sync != nullptr ? terms_json(*sync, unmatched, pictures) : json::array();
  json shift = nullptr;
  if (sync != nullptr && sync->shift) {
    shift = {
        {"best_shift_ms", sync->shift->best_shift_ms},
        {"score_at_best", sync->shift->score_at_best},
    };
  }
  const auto* reason = std::get_if<NotComparable>(&check.screen);
  json reason_json = reason != nullptr ? json(*reason) : json(nullptr);
  if (std::holds_alternative<UnreadShortfall>(check.screen)) {
    reason_json = NotComparable::kNoOcr;
  }
  return {
      {"comparable", comparable},
      {"not_comparable_reason", reason_json},
      {
          "window",
          window ? json{{"t0_ms", window->t0_ms}, {"t1_ms", window->t1_ms}, {"deixis", "none"}}
                 : json(nullptr),
      },
      {"scenes", scenes},
      {"score", sync != nullptr ? json(sync->score) : json(nullptr)},
      {"best_scene_id", sync != nullptr ? or_null(sync->scene_id) : json(nullptr)},
      {"matched_terms", matched},
      {"matched_pictures", pictures},
      {"unmatched_terms", unmatched},
      {"shift_probe", shift},
      {"sync_ok", comparable ? json(sync->ok) : json(nullptr)},
  };
}

}  // namespace

nlohmann::ordered_json timestamp(std::int64_t t_ms, const std::optional<proto::WallClock>& wall) {
  return {
      {"t_ms", t_ms},
      {"wall", wall ? json(proto::format_wall(proto::wall_of(*wall, t_ms))) : json(nullptr)},
  };
}

nlohmann::ordered_json check_data(const NarrationCheck& check, const Snapshot& snapshot,
                                  std::span<const ConsistencyFinding> findings,
                                  const Thresholds& thresholds,
                                  const std::optional<proto::WallClock>& wall) {
  const std::optional<Window> window = window_of(check, thresholds);
  json consistency = json::array();
  for (std::size_t i = 0; i < findings.size(); ++i) {
    const std::int64_t scene_id = findings.subspan(i).front().scene_id;
    const auto scene = std::ranges::find(snapshot.scenes, scene_id, &Scene::scene_id);
    if (scene != snapshot.scenes.end() && in_window(*scene, window)) {
      consistency.push_back(finding_json(findings, i));
    }
  }
  return {
      {"speech", check.speech ? speech_json(check, *check.speech, wall) : json(nullptr)},
      {"screen", screen_json(check, snapshot, thresholds)},
      {"cause", wire_name(check.cause)},
      {"consistency", consistency},
  };
}

}  // namespace democue::compare
