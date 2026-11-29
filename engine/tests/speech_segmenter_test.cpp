#include "democue/speech_segmenter.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

#include "democue/audio_ring.h"

namespace democue {
namespace {

constexpr double kLoud = -20;
constexpr double kQuiet = -60;

// A stretch of constant loudness, `ms` long.
struct Stretch {
  double dbfs;
  std::int64_t ms;
};

constexpr Stretch loud(std::int64_t ms) { return {.dbfs = kLoud, .ms = ms}; }
constexpr Stretch quiet(std::int64_t ms) { return {.dbfs = kQuiet, .ms = ms}; }
constexpr std::int64_t ms(std::int64_t t) { return t * kSamplesPerMs; }

// A segmenter with every request and retain point it produced.
struct Feeder {
  SpeechSegmenter segmenter;
  std::int64_t position = 0;
  std::vector<DecodeRequest> requests;
  std::vector<std::int64_t> retained;
};

// Pushes the timeline through the segmenter as 10 ms frames.
void feed(Feeder& f, std::span<const Stretch> timeline) {
  for (const Stretch& s : timeline) {
    for (std::int64_t t = 0; t < ms(s.ms); t += kVadFrameSamples) {
      if (auto r = f.segmenter.push(f.position, s.dbfs)) {
        f.requests.push_back(*r);
      }
      f.position += kVadFrameSamples;
      f.retained.push_back(f.segmenter.retain_from());
    }
  }
}

std::vector<DecodeRequest> finals_of(const Feeder& f) {
  std::vector<DecodeRequest> out;
  for (const DecodeRequest& r : f.requests) {
    if (r.kind == DecodeKind::kFinal) {
      out.push_back(r);
    }
  }
  return out;
}

TEST(SpeechSegmenterTest, FinalComesHalfASecondIntoTheSilenceAfterSpeech) {
  constexpr std::array kTimeline{quiet(300), loud(1000), quiet(600)};
  Feeder f;
  feed(f, kTimeline);
  const auto finals = finals_of(f);
  ASSERT_EQ(finals.size(), 1U);
  EXPECT_EQ(finals.at(0).utterance_id, 0);
  EXPECT_EQ(finals.at(0).speech_begin_sample, ms(300));
  EXPECT_EQ(finals.at(0).speech_end_sample, ms(1300));
  EXPECT_EQ(finals.at(0).end_sample, ms(1800));   // decided when the silence reached 500 ms
  EXPECT_EQ(finals.at(0).begin_sample, ms(100));  // 200 ms pre-roll
}

TEST(SpeechSegmenterTest, PartialsFollowSpeechEveryHalfSecond) {
  constexpr std::array kTimeline{loud(1200), quiet(600)};
  Feeder f;
  feed(f, kTimeline);
  ASSERT_EQ(f.requests.size(), 3U);
  EXPECT_EQ(f.requests.at(0).kind, DecodeKind::kPartial);
  EXPECT_EQ(f.requests.at(0).end_sample, ms(500));
  EXPECT_EQ(f.requests.at(1).kind, DecodeKind::kPartial);
  EXPECT_EQ(f.requests.at(1).end_sample, ms(1000));
  EXPECT_EQ(f.requests.at(1).speech_end_sample, ms(1000));
  EXPECT_EQ(f.requests.at(1).begin_sample, 0);  // pre-roll cannot go before the stream
  EXPECT_EQ(f.requests.at(2).kind, DecodeKind::kFinal);
  EXPECT_EQ(f.requests.at(2).utterance_id, f.requests.at(0).utterance_id);
}

TEST(SpeechSegmenterTest, AClickShorterThanTheOnsetIsNotSpeech) {
  constexpr std::int64_t kClickMs = static_cast<std::int64_t>(kOnsetFrames - 1) * 10;
  constexpr std::array kTimeline{quiet(100), loud(kClickMs), quiet(1000)};
  Feeder f;
  feed(f, kTimeline);
  EXPECT_TRUE(f.requests.empty());
}

TEST(SpeechSegmenterTest, APauseShorterThanTheEndSilenceKeepsOneUtterance) {
  constexpr std::array kTimeline{loud(1000), quiet(400), loud(1000), quiet(500)};
  Feeder f;
  feed(f, kTimeline);
  const auto finals = finals_of(f);
  ASSERT_EQ(finals.size(), 1U);
  EXPECT_EQ(finals.at(0).speech_begin_sample, 0);
  EXPECT_EQ(finals.at(0).speech_end_sample, ms(2400));
}

TEST(SpeechSegmenterTest, LongSpeechIsCutIntoAForcedFinalAndGoesOn) {
  constexpr std::array kTimeline{loud(26000), quiet(500)};
  Feeder f;
  feed(f, kTimeline);
  const auto finals = finals_of(f);
  ASSERT_EQ(finals.size(), 2U);
  EXPECT_EQ(finals.at(0).speech_end_sample, kMaxUtteranceSamples);
  EXPECT_EQ(finals.at(1).utterance_id, 1);
  EXPECT_EQ(finals.at(1).speech_begin_sample, kMaxUtteranceSamples);
  EXPECT_EQ(finals.at(1).speech_end_sample, ms(26000));
}

TEST(SpeechSegmenterTest, EndOfStreamFinalizesOpenSpeech) {
  constexpr std::array kTimeline{loud(800), quiet(200)};
  Feeder f;
  feed(f, kTimeline);
  const auto open = f.segmenter.finish(f.position);
  EXPECT_TRUE(open.has_value());
  const DecodeRequest final = open.value_or(DecodeRequest{});
  EXPECT_EQ(final.kind, DecodeKind::kFinal);
  EXPECT_EQ(final.speech_end_sample, ms(800));
  EXPECT_EQ(final.end_sample, ms(1000));
  EXPECT_FALSE(f.segmenter.finish(f.position).has_value());
}

TEST(SpeechSegmenterTest, ResetAbandonsTheOpenUtteranceAndNeverReachesBeforeTheSkip) {
  constexpr std::int64_t kResume = ms(5000);
  constexpr std::array kBefore{loud(1000)};
  constexpr std::array kAfter{loud(1000), quiet(500)};
  Feeder f;
  feed(f, kBefore);
  f.segmenter.reset(kResume);
  f.position = kResume;
  feed(f, kAfter);
  const auto finals = finals_of(f);
  ASSERT_EQ(finals.size(), 1U);
  EXPECT_EQ(finals.at(0).utterance_id, 1);  // id 0 may have partials out already
  EXPECT_EQ(finals.at(0).begin_sample, kResume);
}

TEST(SpeechSegmenterTest, RetainedAudioCoversThePrerollAndNeverMovesBack) {
  constexpr std::array kSilence{quiet(1000)};
  constexpr std::array kSpeech{loud(1000)};
  constexpr std::array kRest{quiet(1000), loud(30000)};
  Feeder f;
  feed(f, kSilence);
  EXPECT_EQ(f.segmenter.retain_from(), ms(800));
  feed(f, kSpeech);
  EXPECT_EQ(f.segmenter.retain_from(), ms(800));  // onset at 1000 ms
  feed(f, kRest);
  for (std::size_t i = 1; i < f.retained.size(); ++i) {
    ASSERT_GE(f.retained.at(i), f.retained.at(i - 1)) << "frame " << i;
  }
  for (const DecodeRequest& r : f.requests) {
    EXPECT_LE(r.end_sample - r.begin_sample, static_cast<std::int64_t>(kAudioRingSamples));
  }
}

TEST(SpeechSegmenterTest, FrameLoudnessIsRmsInDecibelsFullScale) {
  constexpr double kAmplitude = 0.5;
  constexpr double kHz = 1000;  // whole periods in one 10 ms frame
  std::vector<float> sine(kVadFrameSamples);
  for (std::size_t i = 0; i < sine.size(); ++i) {
    const double t = static_cast<double>(i) / kSampleRate;
    sine.at(i) = static_cast<float>(kAmplitude * std::sin(2 * std::numbers::pi * kHz * t));
  }
  // RMS of a sine is amplitude / sqrt(2): about -9.03 dBFS.
  EXPECT_NEAR(frame_dbfs(sine), 20 * std::log10(kAmplitude / std::numbers::sqrt2), 0.01);
  EXPECT_LT(frame_dbfs(std::vector<float>(kVadFrameSamples)), kVoicedDbfs);
}

}  // namespace
}  // namespace democue
