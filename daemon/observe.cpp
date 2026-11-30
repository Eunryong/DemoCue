#include "observe.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "democue/compare/report.h"
#include "democue/compare/screen_view.h"
#include "democue/compare/snapshot.h"
#include "democue/compare/wire.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/state_store.h"

namespace democue::daemon {

namespace {

using json = nlohmann::ordered_json;

std::int64_t t_ms_of(const proto::TimeArg& at, const proto::WallClock& wall) {
  if (const auto* session = std::get_if<proto::SessionMs>(&at)) {
    return session->t_ms;
  }
  return proto::t_ms_of(wall, std::get<proto::WallTime>(at));
}

// design.md 8.4 ocr_status; `failed` waits for a stage that catches per-request OCR failures.
const char* ocr_status(const LiveScene& scene) {
  if (std::holds_alternative<compare::OcrResult>(scene.ocr)) {
    return "ready";
  }
  switch (std::get<OcrPhase>(scene.ocr)) {
    case OcrPhase::kNone:
      return "none";
    case OcrPhase::kPending:
      return "pending";
    case OcrPhase::kDropped:
      return "dropped";
  }
  return "none";
}

json scene_json(const LiveScene& scene, std::int64_t now_ms, const proto::WallClock& wall) {
  const bool ready = std::holds_alternative<compare::OcrResult>(scene.ocr) && scene.stable;
  return {
      {"scene_id", scene.scene_id},
      {
          "started",
          {
              {"t_ms", scene.t_start_ms},
              {"wall", proto::format_wall(proto::wall_of(wall, scene.t_start_ms))},
          },
      },
      {"stable", scene.stable.has_value()},
      {"motion_level", scene.motion_level},
      {"ocr_status", ocr_status(scene)},
      {"ocr_age_ms", ready ? json(now_ms - scene.stable->keyframe.t_ms) : json()},
  };
}

struct Listed {
  json text_blocks = json::array();
  std::string full_text;
};

// The view's blocks the flags let through, in reading order (8.4 text_blocks and full_text).
Listed listed(const compare::ScreenView& view, const proto::ObserveArgs& args) {
  Listed out;
  json& blocks = out.text_blocks;
  std::string& full_text = out.full_text;
  for (const compare::ViewBlock& b : view.blocks) {
    const bool subtitle = b.role == compare::Role::kSubtitle;
    if ((subtitle && !args.include_subtitles) || b.confidence < args.min_confidence ||
        std::ssize(blocks) >= args.max_blocks) {
      continue;
    }
    blocks.push_back({
        {"block_id", std::to_string(view.scene_id) + ':' + std::to_string(b.index)},
        {"text", b.text},
        {"confidence", b.confidence},
        {"bbox", {b.box.x, b.box.y, b.box.w, b.box.h}},
        {"line_index", b.line_index},
        {"role", subtitle ? "subtitle" : "ui"},
    });
    full_text += (full_text.empty() ? "" : " ") + b.text;
  }
  return out;
}

}  // namespace

proto::Reply observe(const proto::ObserveArgs& args, const StateStore& store, std::int64_t now_ms,
                     const proto::WallClock& wall) {
  const std::int64_t at = args.at ? t_ms_of(*args.at, wall) : now_ms;
  if (at > now_ms) {
    const auto wait =
        static_cast<std::int64_t>(std::ceil(static_cast<double>(at - now_ms) / wall.speed));
    return proto::Error{
        .code = proto::ErrorCode::kRangeInFuture,
        .message = "--at is later than the session's now",
        .details = {{"now_ms", now_ms}, {"retry_after_ms", wait}},
    };
  }
  const auto [scene, retained_from] = store.read([at](const StoreState& s) {
    const auto after = std::ranges::upper_bound(s.scenes, at, {}, &LiveScene::t_start_ms);
    return std::pair(after == s.scenes.begin() ? std::nullopt : std::optional(*std::prev(after)),
                     s.retained_from_ms);
  });
  if (!scene || at < retained_from) {
    return proto::Error{
        .code = proto::ErrorCode::kRangeEvicted,
        .message = "--at is older than what memory keeps; democue report reads the log",
        .details = {{"retained_from_ms", retained_from}},
    };
  }
  const auto* ocr = std::get_if<compare::OcrResult>(&scene->ocr);
  const compare::ScreenView view =
      ocr != nullptr ? compare::view_screen(scene->scene_id, *ocr, compare::kThresholds)
                     : compare::ScreenView{};
  json consistency = json::array();
  for (std::size_t i = 0; i < view.findings.size(); ++i) {
    consistency.push_back(compare::finding_json(view.findings, i));
  }
  Listed blocks = listed(view, args);
  return json{
      {"scene", scene_json(*scene, now_ms, wall)},
      {"text_blocks", std::move(blocks.text_blocks)},
      {"full_text", std::move(blocks.full_text)},
      {"change_regions", json::array()},  // no change regions until region detection (5.3)
      {"consistency", std::move(consistency)},
  };
}

}  // namespace democue::daemon
