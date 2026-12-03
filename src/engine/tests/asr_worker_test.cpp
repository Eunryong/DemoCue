#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <opencv2/core.hpp>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include "democue/asr.h"
#include "democue/audio_ring.h"
#include "democue/frame_queue.h"
#include "democue/metrics.h"
#include "democue/morphs.h"
#include "democue/session_log.h"
#include "democue/speech.h"
#include "fake_clock.h"
#include "log_files.h"

namespace democue {
namespace {

using std::chrono::milliseconds;

constexpr float kSpeechLevel = 0.1F;  // -20 dBFS, well above the VAD threshold
constexpr milliseconds kDecodeTime{250};

AsrOptions real_time() { return {.speed = 1.0, .intents = {}, .tag_morphs = std::nullopt}; }

void write_ms(AudioRing& ring, std::int64_t ms, float level) {
  ring.write(std::vector<float>(static_cast<std::size_t>(ms * kSamplesPerMs), level));
}

// 300 ms silence, 1 s speech, 600 ms silence: the final is due at 1800 ms, speech ends at 1300 ms.
void write_one_sentence(AudioRing& ring) {
  constexpr std::int64_t kLead = 300;
  constexpr std::int64_t kSpeech = 1000;
  constexpr std::int64_t kTail = 600;
  write_ms(ring, kLead, 0);
  write_ms(ring, kSpeech, kSpeechLevel);
  write_ms(ring, kTail, 0);
}

struct Call {
  std::size_t samples;
  std::int64_t origin_ms;
};

// The model boundary: each decode takes kDecodeTime on the clock and hears one word that starts
// where the decoded audio starts.
class FakeAsr {
 public:
  explicit FakeAsr(test::FakeClock& clock) : clock_(clock) {}
  FakeAsr(const FakeAsr&) = delete;
  FakeAsr& operator=(const FakeAsr&) = delete;
  FakeAsr(FakeAsr&&) = delete;
  FakeAsr& operator=(FakeAsr&&) = delete;
  ~FakeAsr() = default;

  Transcribe transcribe() {
    return [this](std::span<const float> pcm, std::int64_t origin_ms) {
      constexpr std::int64_t kWordMs = 100;
      constexpr float kProb = 0.9F;
      calls_.push_back({.samples = pcm.size(), .origin_ms = origin_ms});
      clock_.advance(kDecodeTime);
      return std::vector<Word>{
          {
              .text = "말",
              .t_start_ms = origin_ms,
              .t_end_ms = origin_ms + kWordMs,
              .prob = kProb,
              .morphs = {},
          },
      };
    };
  }
  [[nodiscard]] const std::vector<Call>& calls() const { return calls_; }

 private:
  test::FakeClock& clock_;
  std::vector<Call> calls_;
};

// Every line of one SessionLog file so far.
std::vector<cv::FileStorage> logged(SessionLog& log, const test::TempDir& dir,
                                    const char* file = "utterances.jsonl") {
  log.write_events();
  std::vector<cv::FileStorage> out;
  for (const std::string& line : test::read_lines(dir.path() / file)) {
    out.push_back(test::parse(line));
  }
  return out;
}

class AsrWorkerTest : public testing::Test {
 protected:
  test::TempDir dir_;
  PipelineMetrics metrics_;
  SessionLog log_{dir_.path(), metrics_, Backpressure::kDropOldest};
  test::FakeClock clock_;
  FakeAsr asr_{clock_};
};

TEST_F(AsrWorkerTest, FinalLatencyRunsFromTheEnergySilenceStart) {
  constexpr milliseconds kAllPlayed{1900};
  AudioRing ring(AudioBackpressure::kDrop);
  write_one_sentence(ring);
  clock_.advance(kAllPlayed);
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(), real_time());
  EXPECT_TRUE(worker.drain(clock_));  // not closed: more audio may come

  const auto lines = logged(log_, dir_);
  ASSERT_EQ(lines.size(), 1U);
  const cv::FileStorage& final = lines.at(0);
  EXPECT_EQ(static_cast<std::string>(final["status"]), "final");
  EXPECT_EQ(static_cast<int>(final["t_start_ms"]), 300);
  EXPECT_EQ(static_cast<int>(final["t_end_ms"]), 1300);
  EXPECT_EQ(static_cast<int>(final["asr_latency_ms"]), 1900 + 250 - 1300);
  EXPECT_EQ(static_cast<int>(final["decode_ms"]), 250);
  EXPECT_EQ(static_cast<std::string>(final["text"]), "말");
  // The final decodes the whole utterance from 200 ms before the onset to the VAD decision.
  EXPECT_EQ(static_cast<int>(final["words"][0]["t_start_ms"]), 100);
  ASSERT_EQ(asr_.calls().size(), 1U);
  EXPECT_EQ(asr_.calls().back().samples, static_cast<std::size_t>((1800 - 100) * kSamplesPerMs));
}

TEST_F(AsrWorkerTest, PartialsFarBehindTheLiveEdgeAreSkippedButTheFinalIsNot) {
  AudioRing ring(AudioBackpressure::kDrop);
  write_one_sentence(ring);
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(), real_time());
  worker.drain(clock_);
  EXPECT_EQ(metrics_.asr_partial_skipped.load(), 2U);  // due at 800 and 1300 ms, read at 1900
  EXPECT_EQ(logged(log_, dir_).size(), 1U);
}

// status, utterance_id and t_end_ms of one utterances.jsonl line.
using Logged = std::tuple<std::string, int, int>;

std::vector<Logged> summarize(const std::vector<cv::FileStorage>& lines) {
  std::vector<Logged> out;
  out.reserve(lines.size());
  for (const cv::FileStorage& line : lines) {
    out.emplace_back(static_cast<std::string>(line["status"]),
                     static_cast<int>(line["utterance_id"]), static_cast<int>(line["t_end_ms"]));
  }
  return out;
}

TEST_F(AsrWorkerTest, PartialsFollowLiveAudioThatIsKeptUpWith) {
  constexpr std::int64_t kChunkMs = 100;
  constexpr int kSpeechChunks = 10;
  constexpr int kTailChunks = 6;
  AudioRing ring(AudioBackpressure::kDrop);
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(), real_time());
  for (int i = 0; i < kSpeechChunks + kTailChunks; ++i) {
    write_ms(ring, kChunkMs, i < kSpeechChunks ? kSpeechLevel : 0);
    clock_.advance(milliseconds(kChunkMs));
    worker.drain(clock_);
  }
  const auto lines = logged(log_, dir_);
  const std::vector<Logged> expected{
      {"partial", 0, 500},
      {"partial", 0, 1000},
      {"final", 0, 1000},
  };
  EXPECT_EQ(summarize(lines), expected);
  EXPECT_TRUE(lines.at(0)["asr_latency_ms"].isNone());
  EXPECT_EQ(metrics_.asr_partial_skipped.load(), 0U);
}

// Comparison 2 reads morphemes from finals only, so partials are not tagged.
TEST_F(AsrWorkerTest, FinalsAreLoggedWithTheirMorphemesAndPartialsWithout) {
  constexpr std::int64_t kChunkMs = 100;
  constexpr int kSpeechChunks = 10;
  constexpr int kTailChunks = 6;
  AudioRing ring(AudioBackpressure::kDrop);
  const TagMorphs every_word = [](std::span<Word> words) {
    for (Word& w : words) {
      w.morphs = {{.form = w.text, .tag = "NNG", .begin = 0, .end = 1}};
    }
  };
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(),
                   {.speed = 1.0, .intents = {}, .tag_morphs = every_word});
  for (int i = 0; i < kSpeechChunks + kTailChunks; ++i) {
    write_ms(ring, kChunkMs, i < kSpeechChunks ? kSpeechLevel : 0);
    clock_.advance(milliseconds(kChunkMs));
    worker.drain(clock_);
  }
  const auto lines = logged(log_, dir_);
  ASSERT_EQ(lines.size(), 3U);
  EXPECT_EQ(lines.at(0)["words"][0]["morphs"].size(), 0U);
  EXPECT_EQ(static_cast<std::string>(lines.at(2)["status"]), "final");
  ASSERT_EQ(lines.at(2)["words"][0]["morphs"].size(), 1U);
  EXPECT_EQ(static_cast<std::string>(lines.at(2)["words"][0]["morphs"][0][0]), "말");
}

TEST_F(AsrWorkerTest, OfflineRunsDecodeFinalsOnlyAndLogNoLatency) {
  AudioRing ring(AudioBackpressure::kBlock);
  write_one_sentence(ring);
  ring.close();
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(), {});
  EXPECT_FALSE(worker.drain(clock_));
  const auto lines = logged(log_, dir_);
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(static_cast<std::string>(lines.at(0)["status"]), "final");
  EXPECT_TRUE(lines.at(0)["asr_latency_ms"].isNone());
  EXPECT_EQ(static_cast<int>(lines.at(0)["decode_ms"]), 250);
  EXPECT_EQ(metrics_.asr_partial_skipped.load(), 0U);
}

TEST_F(AsrWorkerTest, EndOfStreamFinalizesSpeechStillOpen) {
  constexpr std::int64_t kLead = 300;
  constexpr std::int64_t kSpeech = 1000;
  AudioRing ring(AudioBackpressure::kBlock);
  write_ms(ring, kLead, 0);
  write_ms(ring, kSpeech, kSpeechLevel);
  ring.close();
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(), {});
  worker.run(clock_);
  const auto lines = logged(log_, dir_);
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(static_cast<int>(lines.at(0)["t_end_ms"]), 1300);
}

TEST_F(AsrWorkerTest, ABacklogOverEightyPercentIsSkippedAndMarksTheNextUtterance) {
  constexpr std::int64_t kBacklogMs = 25'000;
  AudioRing ring(AudioBackpressure::kDrop);
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(), real_time());
  write_ms(ring, kBacklogMs, kSpeechLevel);
  worker.drain(clock_);
  EXPECT_EQ(metrics_.asr_audio_skipped_ms.load(), 25'000U);
  EXPECT_TRUE(logged(log_, dir_).empty());

  write_one_sentence(ring);
  worker.drain(clock_);
  write_one_sentence(ring);
  worker.drain(clock_);
  const auto lines = logged(log_, dir_);
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(static_cast<int>(lines.at(0)["degraded"]), 1);
  EXPECT_EQ(static_cast<int>(lines.at(0)["t_start_ms"]), 25'300);  // indexes stay play times
  EXPECT_EQ(static_cast<int>(lines.at(1)["degraded"]), 0);
}

TEST_F(AsrWorkerTest, EachFinalRealignsTheIntentsWhoseWindowHoldsIt) {
  const std::vector<NarrationIntent> intents{
      {.intent_id = 0, .text = "말 말", .t_start_ms = 300, .t_end_ms = 4'000},
      {.intent_id = 1, .text = "말", .t_start_ms = 60'000, .t_end_ms = 61'000},
  };
  AudioRing ring(AudioBackpressure::kDrop);
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(),
                   {.speed = 1.0, .intents = intents, .tag_morphs = std::nullopt});
  write_one_sentence(ring);
  worker.drain(clock_);
  write_one_sentence(ring);
  worker.drain(clock_);

  const auto lines = logged(log_, dir_, "alignments.jsonl");
  ASSERT_EQ(lines.size(), 2U);
  const cv::FileStorage& first = lines.at(0);
  EXPECT_EQ(static_cast<int>(first["intent_id"]), 0);
  EXPECT_EQ(first["utterance_ids"].size(), 1U);
  EXPECT_EQ(static_cast<int>(first["missing"]), 1);
  EXPECT_EQ(static_cast<std::string>(first["diffs"][0]["kind"]), "missing");
  EXPECT_EQ(static_cast<int>(first["delay_ms"]), 100 - 300);  // heard word starts at pre-roll
  EXPECT_EQ(static_cast<int>(first["actual_start_ms"]), 100);
  EXPECT_EQ(static_cast<int>(first["actual_end_ms"]), 200);
  const cv::FileStorage& second = lines.at(1);
  EXPECT_EQ(static_cast<int>(second["utterance_ids"][1]), 1);
  EXPECT_EQ(static_cast<int>(second["matched"]), 2);
  EXPECT_EQ(static_cast<int>(second["actual_end_ms"]), 2'100);  // the second final's word
  EXPECT_EQ(second["diffs"].size(), 0U);
}

// The speech edges and finals queued so far, in queue order: kind, utterance_id and t_ms (t_end_ms
// for a final).
using Edge = std::tuple<std::string, std::int64_t, std::int64_t>;

std::vector<Edge> speech_edges(SessionLog& log) {
  std::vector<Edge> out;
  for (const JournalEvent& event : log.write_events()) {
    if (const auto* s = std::get_if<SpeechStarted>(&event)) {
      out.emplace_back("started", s->utterance_id, s->t_ms);
    } else if (const auto* e = std::get_if<SpeechEnded>(&event)) {
      out.emplace_back("ended", e->utterance_id, e->t_ms);
    } else if (const auto* u = std::get_if<Utterance>(&event); u != nullptr && u->final) {
      out.emplace_back("final", u->utterance_id, u->t_end_ms);
    }
  }
  return out;
}

TEST_F(AsrWorkerTest, SpeechEndIsLoggedBeforeItsFinalIsDecoded) {
  AudioRing ring(AudioBackpressure::kDrop);
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(), real_time());
  write_one_sentence(ring);
  worker.drain(clock_);
  const std::vector<Edge> expected{
      {"started", 0, 300},
      {"ended", 0, 1300},
      {"final", 0, 1300},
  };
  EXPECT_EQ(speech_edges(log_), expected);
}

TEST_F(AsrWorkerTest, AForcedCutStartsTheNextUtteranceWithoutEndingSpeech) {
  constexpr std::int64_t kLead = 300;
  constexpr std::int64_t kSpeech = 26'000;
  constexpr std::int64_t kTail = 600;
  AudioRing ring(AudioBackpressure::kBlock);
  write_ms(ring, kLead, 0);
  write_ms(ring, kSpeech, kSpeechLevel);
  write_ms(ring, kTail, 0);
  ring.close();
  AsrWorker worker(ring, log_, metrics_, asr_.transcribe(), {});
  worker.drain(clock_);
  const std::vector<Edge> expected{
      {"started", 0, 300},  {"started", 1, 25'300}, {"final", 0, 25'300},
      {"ended", 1, 26'300}, {"final", 1, 26'300},
  };
  EXPECT_EQ(speech_edges(log_), expected);
}

}  // namespace
}  // namespace democue
