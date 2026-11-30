#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>

#include "democue/compare/report.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "democue/vision.h"
#include "log_files.h"

// SessionLog's bounded queues: what drops, what waits, and what close refuses.
namespace democue {
namespace {

using test::read_lines;
using test::TempDir;

TEST(SessionLogTest, FullEventQueueDropsAndCountsInsteadOfWaiting) {
  constexpr std::size_t kOverflow = 3;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  for (std::size_t i = 0; i < kSessionLogCapacity + kOverflow; ++i) {
    log.record(SceneStart{.scene_id = static_cast<std::int64_t>(i)});
  }
  EXPECT_EQ(metrics.log_dropped.load(), kOverflow);
  log.write_events();
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size(), kSessionLogCapacity);
}

// The writer takes the event lock once per write_events. Offline (kBlock), T2 waits for it
// instead of dropping, so a writer running flat out loses no scene event.
TEST(SessionLogTest, BlockingLogKeepsEverySceneEventWhileTheWriterRuns) {
  constexpr int kRounds = 20;
  constexpr std::size_t kBatch = kSessionLogCapacity - 1;  // the queue never fills
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kBlock);
  std::atomic<int> writes{0};
  std::atomic<bool> done{false};
  std::jthread writer([&] {
    while (!done.load()) {
      log.write_events();
      writes.fetch_add(1);
    }
  });
  for (int round = 0; round < kRounds; ++round) {
    for (std::size_t i = 0; i < kBatch; ++i) {
      log.record(SceneStart{.scene_id = static_cast<std::int64_t>(i)});
    }
    // Two more writes guarantee one whole swap after the batch, so the next batch starts empty.
    const int seen = writes.load();
    while (writes.load() < seen + 2) {
    }
  }
  done.store(true);
  writer.join();
  EXPECT_EQ(metrics.log_dropped.load(), 0U);
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size(), kRounds * kBatch);
}

// Real time (kDropOldest): T2 never waits for the writer's lock. A record that finds it held is
// dropped and counted, so every event is either written or counted. The rounds stay below the
// queue capacity, so every drop here is a lock T2 did not wait for.
TEST(SessionLogTest, RealTimeSceneEventsDropAndCountWhileTheWriterHoldsTheLock) {
  constexpr int kMaxRounds = 1000;
  constexpr std::size_t kBatch = kSessionLogCapacity / 2;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  std::atomic<int> writes{0};
  std::atomic<bool> done{false};
  std::jthread writer([&] {
    while (!done.load()) {
      log.write_events();
      writes.fetch_add(1);
    }
  });
  std::size_t recorded = 0;
  for (int round = 0; round < kMaxRounds && metrics.log_dropped.load() == 0; ++round) {
    for (std::size_t i = 0; i < kBatch; ++i) {
      log.record(SceneStart{.scene_id = static_cast<std::int64_t>(recorded++)});
    }
    const int seen = writes.load();
    while (writes.load() < seen + 2) {
    }
  }
  done.store(true);
  writer.join();
  EXPECT_GT(metrics.log_dropped.load(), 0U);
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size() + metrics.log_dropped.load(), recorded);
}

// The journal writer's loop (T7): every event queued before close is written, with no wake-up
// lost between a record on one thread and the wait on the other.
TEST(SessionLogTest, JournalWriterWritesEveryEventQueuedBeforeClose) {
  constexpr int kEvents = 2000;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kBlock);
  std::jthread journal([&] {
    for (bool open = true; open;) {
      open = log.wait_events();
      log.write_events();
    }
  });
  for (int i = 0; i < kEvents; ++i) {
    log.record(SceneStart{.scene_id = i});
    log.record(Utterance{});
  }
  log.close();
  journal.join();
  EXPECT_EQ(read_lines(dir.path() / "scenes.jsonl").size(), static_cast<std::size_t>(kEvents));
  EXPECT_EQ(read_lines(dir.path() / "utterances.jsonl").size(), static_cast<std::size_t>(kEvents));
  EXPECT_EQ(metrics.log_dropped.load(), 0U);
}

TEST(SessionLogTest, BlockingLogStillDropsWhenTheQueueIsFull) {
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kBlock);
  for (std::size_t i = 0; i <= kSessionLogCapacity; ++i) {
    log.record(SceneStart{.scene_id = static_cast<std::int64_t>(i)});
  }
  EXPECT_EQ(metrics.log_dropped.load(), 1U);
}

TEST(SessionLogTest, FullUtteranceQueueDropsAndCountsInsteadOfWaiting) {
  constexpr std::size_t kOverflow = 2;
  const TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  for (std::size_t i = 0; i < kSessionLogCapacity + kOverflow; ++i) {
    log.record(Utterance{});
  }
  EXPECT_EQ(metrics.log_dropped.load(), kOverflow);
}

// T7 may have written its last batch once the log is closed: a later intent would never be.
TEST(SessionLogTest, AnIntentAfterCloseIsRefused) {
  const test::TempDir dir;
  PipelineMetrics metrics;
  SessionLog log(dir.path(), metrics, Backpressure::kDropOldest);
  const compare::TimedIntent intent{
      .intent_id = 1,
      .text = "도착",
      .t_start_ms = 0,
      .t_end_ms = std::nullopt,
      .hint = {},
  };
  EXPECT_TRUE(log.record(intent));
  log.close();
  EXPECT_FALSE(log.record(intent));
  EXPECT_EQ(log.write_events().size(), 1U);
}

}  // namespace
}  // namespace democue
