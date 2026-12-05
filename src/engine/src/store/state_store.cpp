#include "democue/state_store.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/snapshot.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/ocr_worker.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/vision.h"

namespace democue {

namespace {

// Scene ids grow with time, so the deque is sorted by id. Null when the scene is not retained or
// its scene_start was dropped under backpressure (already counted in log_dropped).
LiveScene* find_scene(std::deque<LiveScene>& scenes, std::int64_t scene_id) {
  const auto it = std::ranges::lower_bound(scenes, scene_id, {}, &LiveScene::scene_id);
  return it != scenes.end() && it->scene_id == scene_id ? &*it : nullptr;
}

compare::OcrResult to_compare(const OcrReady& ready) {
  compare::OcrResult out{
      .image_w = ready.image.width,
      .image_h = ready.image.height,
      .blocks = {},
      .pictures = {},
  };
  out.blocks.reserve(ready.blocks.size());
  for (const OcrBlock& block : ready.blocks) {
    const auto& [tl, tr, br, bl] = block.box;
    out.blocks.push_back({
        .text = block.text,
        .confidence = block.confidence,
        .box = compare::bounding_box({{{tl.x, tl.y}, {tr.x, tr.y}, {br.x, br.y}, {bl.x, bl.y}}}),
    });
  }
  return out;
}

void apply_scene(StoreState& state, const SceneStart& start) {
  if (!state.scenes.empty()) {
    state.scenes.back().t_end_ms = start.t_ms;
  }
  state.scenes.push_back({
      .scene_id = start.scene_id,
      .t_start_ms = start.t_ms,
      .t_end_ms = start.t_ms,
      .stable = std::nullopt,
      .ocr = OcrPhase::kNone,
      .motion_level = 0,
      .motions = {},
  });
  ++state.totals.scenes;
}

void apply_utterance(StoreState& state, const Utterance& u) {
  if (!u.final) {
    state.speech.partial = u;
    return;
  }
  if (state.speech.partial && state.speech.partial->utterance_id == u.utterance_id) {
    state.speech.partial.reset();
  }
  state.speech.last_final_id = u.utterance_id;
  state.finals.push_back(u);
  ++state.totals.finals;
}

void apply_event(StoreState& state, const JournalEvent& event) {
  std::visit(
      [&]<class Event>(const Event& e) {
        if constexpr (std::is_same_v<Event, SceneStart>) {
          apply_scene(state, e);
        } else if constexpr (std::is_same_v<Event, SceneStable>) {
          if (LiveScene* scene = find_scene(state.scenes, e.scene_id)) {
            scene->stable = e;
            scene->ocr = OcrPhase::kPending;
          }
        } else if constexpr (std::is_same_v<Event, SceneMotion>) {
          if (LiveScene* scene = find_scene(state.scenes, e.scene_id)) {
            scene->motions.push_back({
                .t_start_ms = e.t_start_ms,
                .t_end_ms = e.t_end_ms,
                .peak_ratio = static_cast<float>(e.peak_ratio),
                .box = {.x = e.box.x, .y = e.box.y, .w = e.box.width, .h = e.box.height},
            });
          }
        } else if constexpr (std::is_same_v<Event, OcrReady>) {
          ++state.totals.ocr_ready;
          if (LiveScene* scene = find_scene(state.scenes, e.scene_id)) {
            scene->ocr = to_compare(e);
          }
        } else if constexpr (std::is_same_v<Event, OcrDropped>) {
          ++state.totals.ocr_dropped;
          if (LiveScene* scene = find_scene(state.scenes, e.scene_id)) {
            scene->ocr = OcrPhase::kDropped;
          }
        } else if constexpr (std::is_same_v<Event, Utterance>) {
          apply_utterance(state, e);
        } else if constexpr (std::is_same_v<Event, SpeechStarted>) {
          state.speech.speaking = true;
          state.speech.last_started_id = e.utterance_id;
        } else if constexpr (std::is_same_v<Event, SpeechEnded>) {
          state.speech.speaking = false;
        }
        // compare::IntentAlignment and compare::TimedIntent are for their files only; no query
        // reads them from the store.
      },
      event);
}

// The current scene stays, however old, so observe always has one.
void trim(StoreState& state, std::chrono::milliseconds retention) {
  const std::int64_t from = state.media_now_ms - retention.count();
  if (from <= state.retained_from_ms) {
    return;
  }
  state.retained_from_ms = from;
  while (state.scenes.size() > 1 && state.scenes.front().t_end_ms <= from) {
    state.scenes.pop_front();
  }
  while (!state.finals.empty() && state.finals.front().t_end_ms <= from) {
    state.finals.pop_front();
  }
}

bool ocr_can_arrive(const LiveScene& scene, bool current) {
  const auto* phase = std::get_if<OcrPhase>(&scene.ocr);
  return phase != nullptr &&
         (*phase == OcrPhase::kPending || (current && *phase == OcrPhase::kNone));
}

std::variant<compare::NoOcr, compare::OcrResult> compare_ocr(const LiveScene& scene) {
  if (const auto* ready = std::get_if<compare::OcrResult>(&scene.ocr)) {
    return *ready;
  }
  return std::get<OcrPhase>(scene.ocr) == OcrPhase::kDropped ? compare::NoOcr::kDropped
                                                             : compare::NoOcr::kUnstable;
}

}  // namespace

StateStore::StateStore(std::chrono::milliseconds retention) : retention_(retention) {}

void StateStore::apply(std::span<const JournalEvent> batch, std::int64_t media_now_ms,
                       float motion_level) {
  {
    const std::unique_lock lock(mutex_);
    for (const JournalEvent& event : batch) {
      apply_event(state_, event);
    }
    state_.media_now_ms = std::max(state_.media_now_ms, media_now_ms);
    if (!state_.scenes.empty()) {
      state_.scenes.back().motion_level = motion_level;
    }
    trim(state_, retention_);
    ++state_.version;
  }
  changed_.notify_all();
}

void StateStore::close(std::optional<std::string> engine_error) {
  {
    const std::unique_lock lock(mutex_);
    if (!state_.engine_error) {
      state_.engine_error = std::move(engine_error);
    }
    state_.closed = true;
    ++state_.version;
  }
  changed_.notify_all();
}

void StateStore::wait_change(std::uint64_t seen,
                             std::chrono::steady_clock::time_point deadline) const {
  std::shared_lock lock(mutex_);
  waiters_.fetch_add(1);
  changed_.wait_until(lock, deadline, [&] { return state_.version != seen || state_.closed; });
  waiters_.fetch_sub(1);
}

std::size_t StateStore::waiters() const { return waiters_.load(); }

LiveSnapshot live_snapshot(const StoreState& state) {
  LiveSnapshot out;
  out.snapshot.scenes.reserve(state.scenes.size());
  for (const LiveScene& scene : state.scenes) {
    const bool current = &scene == &state.scenes.back();
    if (ocr_can_arrive(scene, current)) {
      out.ocr_pending_scenes.push_back(scene.scene_id);
    }
    out.snapshot.scenes.push_back({
        .scene_id = scene.scene_id,
        .t_start_ms = scene.t_start_ms,
        .t_end_ms = current ? state.media_now_ms : scene.t_end_ms,
        .ocr = compare_ocr(scene),
        .motions = scene.motions,
    });
  }
  out.snapshot.finals.assign(state.finals.begin(), state.finals.end());
  return out;
}

void run_journal(SessionLog& log, StateStore& store, const PipelineMetrics& metrics) {
  for (;;) {
    const bool open = log.wait_events();
    const std::span<const JournalEvent> batch = log.write_events();
    store.apply(batch,
                std::max(metrics.last_frame_ms.load(std::memory_order_relaxed),
                         metrics.audio_end_ms.load(std::memory_order_relaxed)),
                metrics.motion_level.load(std::memory_order_relaxed));
    if (!open) {
      return;
    }
  }
}

}  // namespace democue
