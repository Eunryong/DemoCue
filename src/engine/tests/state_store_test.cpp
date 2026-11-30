#include "democue/state_store.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <opencv2/core.hpp>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "democue/compare/snapshot.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/ocr.h"
#include "democue/ocr_worker.h"
#include "democue/session_log.h"
#include "democue/shared/log_names.h"
#include "democue/speech.h"
#include "democue/vision.h"
#include "log_files.h"

namespace democue {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using std::chrono::steady_clock;

// Long enough never to pass in a passing test; the waits it bounds return on a store change.
constexpr seconds kNever{30};

OcrReady ocr_ready(std::int64_t scene_id, const std::string& text) {
  constexpr int kWidth = 1280;
  constexpr int kHeight = 720;
  constexpr float kConfidence = 0.9F;
  const Quad quad{
      cv::Point2f{10.5F, 20},
      cv::Point2f{110, 20.2F},
      cv::Point2f{110, 44},
      cv::Point2f{10, 44.7F},
  };
  return {
      .scene_id = scene_id,
      .keyframe_t_ms = 0,
      .image = cv::Size(kWidth, kHeight),
      .t_ms = 0,
      .latency_ms = std::nullopt,
      .detect_ms = 0,
      .recognize_ms = 0,
      .blocks = {{.text = text, .confidence = kConfidence, .box = quad}},
  };
}

Utterance utterance(std::int64_t id, std::int64_t start_ms, std::int64_t end_ms, bool final) {
  return {
      .utterance_id = id,
      .t_start_ms = start_ms,
      .t_end_ms = end_ms,
      .text = "말",
      .words = {},
      .avg_prob = 0,
      .degraded = false,
      .final = final ? std::optional(FinalInfo{}) : std::nullopt,
  };
}

StoreState state_of(const StateStore& store) {
  return store.read([](const StoreState& s) { return s; });
}

TEST(StateStoreTest, ScenesCarryTheirStabilityAndOcr) {
  StateStore store;
  const std::vector<JournalEvent> batch{
      SceneStart{.scene_id = 0, .t_ms = 0},
      SceneStable{.scene_id = 0, .t_ms = 330, .keyframe = {.t_ms = 99}},
      SceneStart{.scene_id = 1, .t_ms = 4000, .transition = Transition::kCut},
      SceneStable{.scene_id = 1, .t_ms = 4400, .keyframe = {.t_ms = 4300}},
      ocr_ready(0, "도착"),
      OcrDropped{.scene_id = 1},
      SceneStart{.scene_id = 2, .t_ms = 5200},
      SceneStable{.scene_id = 2, .t_ms = 5600, .keyframe = {.t_ms = 5500}},
  };
  constexpr std::int64_t kNow = 6000;
  constexpr float kMotion = 0.25F;
  store.apply(batch, kNow, kMotion);

  const StoreState s = state_of(store);
  ASSERT_EQ(s.scenes.size(), 3U);
  EXPECT_EQ(s.scenes.at(0).t_end_ms, 4000);
  ASSERT_TRUE(s.scenes.at(0).stable.has_value());
  EXPECT_EQ(s.scenes.at(0).stable.value_or(SceneStable{}).keyframe.t_ms, 99);
  const auto& ocr = std::get<compare::OcrResult>(s.scenes.at(0).ocr);
  EXPECT_EQ(ocr.image_w, 1280);
  ASSERT_EQ(ocr.blocks.size(), 1U);
  EXPECT_EQ(ocr.blocks.at(0).text, "도착");
  EXPECT_EQ(ocr.blocks.at(0).box.x, 10);
  EXPECT_EQ(ocr.blocks.at(0).box.y, 20);
  EXPECT_EQ(ocr.blocks.at(0).box.w, 100);
  EXPECT_EQ(ocr.blocks.at(0).box.h, 25);
  EXPECT_EQ(std::get<OcrPhase>(s.scenes.at(1).ocr), OcrPhase::kDropped);
  EXPECT_EQ(std::get<OcrPhase>(s.scenes.at(2).ocr), OcrPhase::kPending);
  EXPECT_FLOAT_EQ(s.scenes.back().motion_level, kMotion);
  EXPECT_FLOAT_EQ(s.scenes.at(0).motion_level, 0);
  EXPECT_EQ(s.media_now_ms, 6000);
  EXPECT_EQ(s.totals.scenes, 3U);
  EXPECT_EQ(s.totals.ocr_ready, 1U);
  EXPECT_EQ(s.totals.ocr_dropped, 1U);
}

TEST(StateStoreTest, SpeechEdgesAndUtterancesTrackTheSpeaker) {
  StateStore store;
  const std::vector<JournalEvent> speaking{
      SpeechStarted{.utterance_id = 0, .t_ms = 300},
      utterance(0, 300, 800, false),
  };
  const std::vector<JournalEvent> ended{
      SpeechEnded{.utterance_id = 0, .t_ms = 1300},
      utterance(0, 300, 1300, true),
  };
  constexpr std::int64_t kPartialAt = 800;
  constexpr std::int64_t kFinalAt = 1900;
  store.apply(speaking, kPartialAt, 0);
  StoreState s = state_of(store);
  EXPECT_TRUE(s.speech.speaking);
  EXPECT_EQ(s.speech.last_started_id, 0);
  EXPECT_EQ(s.speech.last_final_id, -1);
  ASSERT_TRUE(s.speech.partial.has_value());

  store.apply(ended, kFinalAt, 0);
  s = state_of(store);
  EXPECT_FALSE(s.speech.speaking);
  EXPECT_EQ(s.speech.last_final_id, 0);
  EXPECT_FALSE(s.speech.partial.has_value());
  ASSERT_EQ(s.finals.size(), 1U);
  EXPECT_EQ(s.finals.at(0).t_end_ms, 1300);
  EXPECT_EQ(s.totals.finals, 1U);
}

TEST(StateStoreTest, RetentionDropsWhatEndedBeforeTheWindowButKeepsTotals) {
  constexpr milliseconds kRetain{10'000};
  StateStore store(kRetain);
  const std::vector<JournalEvent> batch{
      SceneStart{.scene_id = 0, .t_ms = 0},      utterance(0, 1000, 2000, true),
      SceneStart{.scene_id = 1, .t_ms = 5000},   utterance(1, 8000, 12'000, true),
      SceneStart{.scene_id = 2, .t_ms = 14'000},
  };
  constexpr std::int64_t kFirst = 14'000;
  constexpr std::int64_t kLater = 25'000;  // the window now starts at 15 s
  store.apply(batch, kFirst, 0);
  store.apply({}, kLater, 0);

  const StoreState s = state_of(store);
  EXPECT_EQ(s.retained_from_ms, 15'000);
  ASSERT_EQ(s.scenes.size(), 1U);  // scene 2 is current: kept however old
  EXPECT_EQ(s.scenes.front().scene_id, 2);
  EXPECT_TRUE(s.finals.empty());
  EXPECT_EQ(s.totals.scenes, 3U);
  EXPECT_EQ(s.totals.finals, 2U);
}

TEST(StateStoreTest, RetentionKeepsWhatEndsInsideTheWindow) {
  constexpr milliseconds kRetain{10'000};
  StateStore store(kRetain);
  const std::vector<JournalEvent> batch{
      SceneStart{.scene_id = 0, .t_ms = 0},
      SceneStart{.scene_id = 1, .t_ms = 1500},
      utterance(0, 3000, 6000, true),
      SceneStart{.scene_id = 2, .t_ms = 7000},
  };
  constexpr std::int64_t kNow = 12'000;  // the window starts at 2 s
  store.apply(batch, kNow, 0);

  const StoreState s = state_of(store);
  EXPECT_EQ(s.retained_from_ms, 2000);
  ASSERT_EQ(s.scenes.size(), 2U);
  EXPECT_EQ(s.scenes.front().scene_id, 1);
  EXPECT_EQ(s.finals.size(), 1U);
}

TEST(StateStoreTest, EveryApplyAndCloseBumpsTheVersion) {
  StateStore store;
  EXPECT_EQ(state_of(store).version, 0U);
  store.apply({}, 0, 0);
  store.apply({}, 0, 0);
  EXPECT_EQ(state_of(store).version, 2U);
  store.close("ocr failed");
  store.close(std::nullopt);
  const StoreState s = state_of(store);
  EXPECT_EQ(s.version, 4U);
  EXPECT_TRUE(s.closed);
  EXPECT_EQ(s.engine_error, "ocr failed");  // the first error is kept
}

// Spins until a thread is parked in wait_change, so the change below is one it must wake for.
void wait_for_waiter(const StateStore& store) {
  while (store.waiters() == 0) {
    std::this_thread::yield();
  }
}

TEST(StateStoreTest, WaitChangeWakesOnApply) {
  StateStore store;
  auto waiter = std::async(std::launch::async, [&] {
    store.wait_change(0, steady_clock::now() + kNever);
    return state_of(store).scenes.size();
  });
  wait_for_waiter(store);
  store.apply(std::vector<JournalEvent>{SceneStart{.scene_id = 0}}, 0, 0);
  EXPECT_EQ(waiter.get(), 1U);
  EXPECT_EQ(store.waiters(), 0U);
}

TEST(StateStoreTest, WaitChangeWakesOnClose) {
  StateStore store;
  auto waiter = std::async(std::launch::async, [&] {
    store.wait_change(0, steady_clock::now() + kNever);
    return state_of(store).closed;
  });
  wait_for_waiter(store);
  store.close(std::nullopt);
  EXPECT_TRUE(waiter.get());
}

TEST(StateStoreTest, WaitChangeReturnsAtOnceForAVersionAlreadyPassedOrADeadlineGone) {
  StateStore store;
  store.apply({}, 0, 0);
  store.wait_change(0, steady_clock::now() + kNever);  // version is 1 already
  store.wait_change(1, steady_clock::now());
  EXPECT_EQ(store.waiters(), 0U);
}

TEST(LiveSnapshotTest, ScenesWithoutOcrYetAreUnstableAndListedAsPending) {
  const std::vector<JournalEvent> batch{
      SceneStart{.scene_id = 0, .t_ms = 0},
      SceneStable{.scene_id = 0, .t_ms = 300, .keyframe = {}},
      ocr_ready(0, "a"),
      SceneStart{.scene_id = 1, .t_ms = 1000},
      SceneStart{.scene_id = 2, .t_ms = 2000},
      SceneStable{.scene_id = 2, .t_ms = 2300, .keyframe = {}},
      SceneStart{.scene_id = 3, .t_ms = 3000},
      SceneStable{.scene_id = 3, .t_ms = 3300, .keyframe = {}},
      OcrDropped{.scene_id = 3},
      SceneStart{.scene_id = 4, .t_ms = 4000},
      utterance(0, 100, 900, true),
  };
  constexpr std::int64_t kNow = 4500;
  StateStore store;
  store.apply(batch, kNow, 0);

  const LiveSnapshot live = store.read(live_snapshot);
  const auto& scenes = live.snapshot.scenes;
  ASSERT_EQ(scenes.size(), 5U);
  EXPECT_TRUE(std::holds_alternative<compare::OcrResult>(scenes.at(0).ocr));
  EXPECT_EQ(std::get<compare::NoOcr>(scenes.at(1).ocr), compare::NoOcr::kUnstable);  // never stable
  EXPECT_EQ(std::get<compare::NoOcr>(scenes.at(2).ocr), compare::NoOcr::kUnstable);  // pending
  EXPECT_EQ(std::get<compare::NoOcr>(scenes.at(3).ocr), compare::NoOcr::kDropped);
  EXPECT_EQ(std::get<compare::NoOcr>(scenes.at(4).ocr), compare::NoOcr::kUnstable);  // current
  EXPECT_EQ(scenes.at(3).t_end_ms, 4000);
  EXPECT_EQ(scenes.at(4).t_end_ms, kNow);
  EXPECT_EQ(live.ocr_pending_scenes, (std::vector<std::int64_t>{2, 4}));
  EXPECT_EQ(live.snapshot.finals.size(), 1U);
}

// T7 over a temp log, closed and joined when the test ends.
class Journal {
 public:
  Journal() = default;
  Journal(const Journal&) = delete;
  Journal& operator=(const Journal&) = delete;
  Journal(Journal&&) = delete;
  Journal& operator=(Journal&&) = delete;
  ~Journal() { log_.close(); }

  void close_and_join() {
    log_.close();
    thread_.join();
  }
  SessionLog& log() { return log_; }
  [[nodiscard]] const StateStore& store() const { return store_; }
  PipelineMetrics& metrics() { return metrics_; }
  [[nodiscard]] std::vector<std::string> lines(const char* file) const {
    return test::read_lines(dir_.path() / file);
  }

 private:
  test::TempDir dir_;
  PipelineMetrics metrics_;
  SessionLog log_{dir_.path(), metrics_, Backpressure::kDropOldest};
  StateStore store_;
  std::jthread thread_{[this] { run_journal(log_, store_, metrics_); }};  // last: joined first
};

bool first_scene_has_ocr(const StoreState& s) {
  return !s.scenes.empty() && std::holds_alternative<compare::OcrResult>(s.scenes.front().ocr);
}

// No tick in between: the store changes once per batch T7 applies, and the loop waits for each.
TEST(JournalTest, AnOcrResultReachesTheStoreAsSoonAsT7AppliesIt) {
  Journal journal;
  journal.log().record(SceneStart{.scene_id = 0, .t_ms = 0});
  journal.log().record(SceneStable{.scene_id = 0, .t_ms = 0, .keyframe = {}});
  journal.log().record(ocr_ready(0, "도착"));
  const auto deadline = steady_clock::now() + kNever;
  const StateStore& store = journal.store();
  for (StoreState s = state_of(store); !first_scene_has_ocr(s) && steady_clock::now() < deadline;
       s = state_of(store)) {
    store.wait_change(s.version, deadline);
  }
  EXPECT_TRUE(first_scene_has_ocr(state_of(store)));
}

TEST(JournalTest, TheFilesAndTheStoreHoldTheSameEvents) {
  constexpr std::int64_t kScenes = 50;
  constexpr std::int64_t kSceneMs = 1000;
  constexpr std::int64_t kSpeechMs = 500;
  Journal journal;
  journal.metrics().last_frame_ms = kScenes * kSceneMs;
  for (std::int64_t i = 0; i < kScenes; ++i) {
    journal.log().record(SceneStart{.scene_id = i, .t_ms = i * kSceneMs});
    journal.log().record(utterance(i, i * kSceneMs, (i * kSceneMs) + kSpeechMs, true));
  }
  journal.log().record(SpeechStarted{.utterance_id = kScenes, .t_ms = kScenes * kSceneMs});
  journal.close_and_join();

  const StoreState s = state_of(journal.store());
  const auto scene_lines = journal.lines("scenes.jsonl");
  ASSERT_EQ(s.scenes.size(), scene_lines.size());
  for (std::size_t i = 0; i < scene_lines.size(); ++i) {
    EXPECT_EQ(static_cast<int>(test::parse(scene_lines.at(i))["scene_id"]),
              s.scenes.at(i).scene_id);
  }
  EXPECT_EQ(s.finals.size(), journal.lines("utterances.jsonl").size());  // edges have no file
  EXPECT_TRUE(s.speech.speaking);
  EXPECT_EQ(s.media_now_ms, kScenes * kSceneMs);
}

}  // namespace
}  // namespace democue
