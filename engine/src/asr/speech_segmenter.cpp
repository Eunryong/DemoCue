#include "democue/speech_segmenter.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>

namespace democue {

namespace {

constexpr double kSilenceFloorDbfs = -120;  // below any real recording; log10(0) is undefined
constexpr double kPowerToDb = 10;

}  // namespace

double frame_dbfs(std::span<const float> frame) {
  double power = 0;
  for (const float s : frame) {
    power += static_cast<double>(s) * s;
  }
  power /= static_cast<double>(frame.size());
  return power > 0 ? std::max(kPowerToDb * std::log10(power), kSilenceFloorDbfs)
                   : kSilenceFloorDbfs;
}

std::optional<DecodeRequest> SpeechSegmenter::push(std::int64_t frame_begin, double dbfs) {
  assert(frame_begin == position_);
  const std::int64_t frame_end = frame_begin + kVadFrameSamples;
  position_ = frame_end;
  const bool voiced = dbfs > kVoicedDbfs;
  if (auto* speaking = std::get_if<Speaking>(&phase_)) {
    return speak(*speaking, frame_end, voiced);
  }
  if (!voiced) {
    phase_ = Idle{};
    return std::nullopt;
  }
  const auto* onset = std::get_if<Onset>(&phase_);
  const Onset next = onset != nullptr ? Onset{.first_sample = onset->first_sample,
                                              .voiced_frames = onset->voiced_frames + 1,}
                                      : Onset{.first_sample = frame_begin, .voiced_frames = 1};
  if (next.voiced_frames < kOnsetFrames) {
    phase_ = next;
  } else {
    phase_ = Speaking{
        .onset_sample = next.first_sample,
        .next_partial_sample = next.first_sample + kPartialStepSamples,
        .silence_start = std::nullopt,
    };
  }
  return std::nullopt;
}

std::optional<DecodeRequest> SpeechSegmenter::speak(Speaking& s, std::int64_t frame_end,
                                                    bool voiced) {
  if (voiced) {
    s.silence_start.reset();
  } else if (!s.silence_start) {
    s.silence_start = frame_end - kVadFrameSamples;
  }
  if (s.silence_start && frame_end - *s.silence_start >= kEndSilenceSamples) {
    const DecodeRequest final = request(DecodeKind::kFinal, s, frame_end, *s.silence_start);
    ++utterance_id_;
    phase_ = Idle{};
    return final;
  }
  if (frame_end - s.onset_sample >= kMaxUtteranceSamples) {
    const DecodeRequest final =
        request(DecodeKind::kFinal, s, frame_end, s.silence_start.value_or(frame_end));
    ++utterance_id_;
    phase_ = voiced ? Phase{Speaking{
                          .onset_sample = frame_end,
                          .next_partial_sample = frame_end + kPartialStepSamples,
                          .silence_start = std::nullopt,
                      }}
                    : Phase{Idle{}};
    return final;
  }
  if (voiced && frame_end >= s.next_partial_sample) {
    s.next_partial_sample = frame_end + kPartialStepSamples;
    return request(DecodeKind::kPartial, s, frame_end, frame_end);
  }
  return std::nullopt;
}

std::optional<DecodeRequest> SpeechSegmenter::finish(std::int64_t end_sample) {
  const auto* speaking = std::get_if<Speaking>(&phase_);
  if (speaking == nullptr) {
    return std::nullopt;
  }
  const DecodeRequest final = request(DecodeKind::kFinal, *speaking, end_sample,
                                      speaking->silence_start.value_or(end_sample));
  ++utterance_id_;
  phase_ = Idle{};
  return final;
}

void SpeechSegmenter::reset(std::int64_t resume_sample) {
  if (std::holds_alternative<Speaking>(phase_)) {
    ++utterance_id_;  // its partials may already be out under the current id
  }
  phase_ = Idle{};
  position_ = resume_sample;
  floor_ = resume_sample;
}

std::int64_t SpeechSegmenter::retain_from() const {
  if (const auto* speaking = std::get_if<Speaking>(&phase_)) {
    return decode_begin(speaking->onset_sample);
  }
  if (const auto* onset = std::get_if<Onset>(&phase_)) {
    return decode_begin(onset->first_sample);
  }
  return decode_begin(position_);
}

std::optional<OpenSpeech> SpeechSegmenter::speech() const {
  if (const auto* speaking = std::get_if<Speaking>(&phase_)) {
    return OpenSpeech{.utterance_id = utterance_id_, .onset_sample = speaking->onset_sample};
  }
  return std::nullopt;
}

DecodeRequest SpeechSegmenter::request(DecodeKind kind, const Speaking& s, std::int64_t end,
                                       std::int64_t speech_end) const {
  return {
      .kind = kind,
      .utterance_id = utterance_id_,
      .begin_sample = decode_begin(s.onset_sample),
      .end_sample = end,
      .speech_begin_sample = s.onset_sample,
      .speech_end_sample = speech_end,
  };
}

std::int64_t SpeechSegmenter::decode_begin(std::int64_t onset) const {
  return std::max(floor_, onset - kPrerollSamples);
}

}  // namespace democue
