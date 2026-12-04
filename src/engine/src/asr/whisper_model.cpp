#include <ggml.h>
#include <whisper.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "democue/asr.h"
#include "democue/audio_ring.h"
#include "democue/speech.h"

namespace democue {

namespace {

// whisper_full rejects input shorter than 1 s ("input is too short"), so a short partial is padded
// with silence; the 10 ms margin covers its rounding to 10 ms units.
constexpr std::size_t kMinDecodeSamples = kSampleRate + (10 * kSamplesPerMs);

void log_errors_only(ggml_log_level level, const char* text, void* /*user_data*/) {
  if (level == GGML_LOG_LEVEL_ERROR) {
    std::fputs(text, stderr);
  }
}

whisper_full_params decode_params(const std::string& language) {
  whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
  params.language = language.c_str();
  params.print_progress = false;
  params.print_realtime = false;
  params.print_timestamps = false;
  params.print_special = false;
  params.token_timestamps = true;
  params.no_context = true;
  params.suppress_nst = true;
  return params;
}

}  // namespace

void WhisperModel::Free::operator()(whisper_context* ctx) const { whisper_free(ctx); }

WhisperModel::WhisperModel(const std::filesystem::path& model, std::string language)
    : language_(std::move(language)) {
  whisper_log_set(log_errors_only, nullptr);
  whisper_context_params params = whisper_context_default_params();
  params.use_gpu = true;
  params.flash_attn = true;
  ctx_.reset(whisper_init_from_file_with_params(model.c_str(), params));
  if (!ctx_) {
    throw std::runtime_error("cannot load whisper model " + model.string());
  }
  padded_.reserve(kMinDecodeSamples);
  transcribe(std::vector<float>(kSampleRate), 0);
}

std::vector<Word> WhisperModel::transcribe(std::span<const float> pcm, std::int64_t origin_ms) {
  if (pcm.size() < kMinDecodeSamples) {
    padded_.assign(pcm.begin(), pcm.end());
    padded_.resize(kMinDecodeSamples, 0);
    pcm = padded_;
  }
  whisper_context* ctx = ctx_.get();
  if (whisper_full(ctx, decode_params(language_), pcm.data(), static_cast<int>(pcm.size())) != 0) {
    throw std::runtime_error("whisper decode failed");
  }
  tokens_.clear();
  const whisper_token eot = whisper_token_eot(ctx);
  for (int s = 0; s < whisper_full_n_segments(ctx); ++s) {
    for (int t = 0; t < whisper_full_n_tokens(ctx, s); ++t) {
      const whisper_token_data data = whisper_full_get_token_data(ctx, s, t);
      if (data.id >= eot) {
        continue;  // special and timestamp tokens carry no text
      }
      tokens_.push_back({
          .bytes = whisper_full_get_token_text(ctx, s, t),
          .t0_cs = data.t0,
          .t1_cs = data.t1,
          .prob = data.p,
      });
    }
  }
  return group_words(tokens_, origin_ms);
}

}  // namespace democue
