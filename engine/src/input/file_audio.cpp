extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/codec.h>
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "democue/audio_ring.h"
#include "democue/metrics.h"
#include "democue/session_clock.h"
#include "democue/sources.h"
#include "pacing.h"

namespace democue {

namespace {

namespace fs = std::filesystem;

// One T4 block: 20 ms, the upper end of a capture callback period (design.md 4.1).
constexpr std::size_t kAudioBlockSamples = 20 * kSamplesPerMs;
constexpr double kMillisPerSecond = 1000;

struct FormatClose {
  void operator()(AVFormatContext* p) const { avformat_close_input(&p); }
};
struct CodecFree {
  void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
};
struct ResamplerFree {
  void operator()(SwrContext* p) const { swr_free(&p); }
};
struct PacketFree {
  void operator()(AVPacket* p) const { av_packet_free(&p); }
};
struct FrameFree {
  void operator()(AVFrame* p) const { av_frame_free(&p); }
};
using Format = std::unique_ptr<AVFormatContext, FormatClose>;
using Codec = std::unique_ptr<AVCodecContext, CodecFree>;
using Resampler = std::unique_ptr<SwrContext, ResamplerFree>;
using Packet = std::unique_ptr<AVPacket, PacketFree>;
using Frame = std::unique_ptr<AVFrame, FrameFree>;

[[noreturn]] void fail(const fs::path& file, const std::string& what) {
  throw std::runtime_error("cannot decode audio " + file.string() + ": " + what);
}

Format open_input(const fs::path& file) {
  av_log_set_level(AV_LOG_ERROR);  // FFmpeg's informational lines would clutter stderr
  AVFormatContext* raw = nullptr;
  if (avformat_open_input(&raw, file.c_str(), nullptr, nullptr) < 0) {
    throw std::runtime_error("cannot open media " + file.string());
  }
  Format format(raw);
  if (avformat_find_stream_info(format.get(), nullptr) < 0) {
    throw std::runtime_error("cannot read streams of " + file.string());
  }
  return format;
}

// Decoder and 16 kHz mono float resampler for the best audio stream of one file.
class AudioDecoder {
 public:
  explicit AudioDecoder(const fs::path& file) : file_(file), format_(open_input(file)) {
    const AVCodec* decoder = nullptr;
    stream_ = av_find_best_stream(format_.get(), AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
    if (stream_ < 0) {
      fail(file, "no audio stream");
    }
    codec_.reset(avcodec_alloc_context3(decoder));
    const AVStream* stream = format_->streams[stream_];  // NOLINT: FFmpeg's C array of streams
    if (!codec_ || avcodec_parameters_to_context(codec_.get(), stream->codecpar) < 0 ||
        avcodec_open2(codec_.get(), decoder, nullptr) < 0) {
      fail(file, "cannot open the decoder");
    }
    const AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
    SwrContext* swr = nullptr;
    if (swr_alloc_set_opts2(&swr, &mono, AV_SAMPLE_FMT_FLT, kSampleRate, &codec_->ch_layout,
                            codec_->sample_fmt, codec_->sample_rate, 0, nullptr) < 0) {
      fail(file, "cannot set up resampling");
    }
    resampler_.reset(swr);
    if (swr_init(resampler_.get()) < 0) {
      fail(file, "cannot set up resampling");
    }
  }

  std::vector<float> decode_all() {
    const Packet packet(av_packet_alloc());
    int read = 0;
    while ((read = av_read_frame(format_.get(), packet.get())) >= 0) {
      if (packet->stream_index == stream_) {
        send(packet.get());
      }
      av_packet_unref(packet.get());
    }
    if (read != AVERROR_EOF) {
      fail(file_, "read error before the end of the file");
    }
    send(nullptr);
    append(nullptr);
    return std::move(pcm_);
  }

 private:
  // Sends one packet, or the end of stream for nullptr, and converts every frame it yields.
  void send(const AVPacket* packet) {
    if (avcodec_send_packet(codec_.get(), packet) < 0) {
      fail(file_, "corrupt audio packet");
    }
    int received = 0;
    while ((received = avcodec_receive_frame(codec_.get(), frame_.get())) == 0) {
      append(frame_.get());
    }
    if (received != AVERROR(EAGAIN) && received != AVERROR_EOF) {
      fail(file_, "corrupt audio frame");
    }
  }

  // Resamples `frame` onto pcm_; nullptr flushes the samples the resampler still holds.
  void append(const AVFrame* frame) {
    const int in_count = frame != nullptr ? frame->nb_samples : 0;
    const int capacity = swr_get_out_samples(resampler_.get(), in_count);
    const std::size_t old_size = pcm_.size();
    pcm_.resize(old_size + static_cast<std::size_t>(std::max(capacity, 0)));
    auto* out = reinterpret_cast<std::uint8_t*>(  // NOLINT: swr_convert takes byte planes
        pcm_.data() + old_size);                  // NOLINT: offset into the resized buffer
    const int converted = swr_convert(resampler_.get(), &out, capacity,
                                      frame != nullptr ? frame->extended_data : nullptr, in_count);
    if (converted < 0) {
      fail(file_, "resampling failed");
    }
    pcm_.resize(old_size + static_cast<std::size_t>(converted));
  }

  fs::path file_;
  Format format_;
  int stream_ = -1;
  Codec codec_;
  Resampler resampler_;
  Frame frame_{av_frame_alloc()};
  std::vector<float> pcm_;
};

}  // namespace

bool has_video(const fs::path& file) {
  const Format format = open_input(file);
  return av_find_best_stream(format.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) >= 0;
}

std::vector<float> decode_audio_file(const fs::path& file) {
  return AudioDecoder(file).decode_all();
}

FileAudioSource::FileAudioSource(const fs::path& file, std::optional<double> speed,
                                 std::int64_t offset_ms)
    : pcm_(decode_audio_file(file)), speed_(speed) {
  assert(!speed || *speed > 0);
  // The ring's sample index is the session time, so the offset becomes leading silence or a cut.
  const auto shift = static_cast<std::size_t>(std::abs(offset_ms) * kSamplesPerMs);
  if (offset_ms > 0) {
    pcm_.insert(pcm_.begin(), shift, 0.0F);
  } else {
    pcm_.erase(pcm_.begin(),
               pcm_.begin() + static_cast<std::ptrdiff_t>(std::min(shift, pcm_.size())));
  }
}

void FileAudioSource::start(AudioRing& ring, SessionClock& clock, PipelineMetrics& metrics) {
  thread_ = std::jthread(
      [this, &ring, &clock, &metrics] { run(stop_.get_token(), ring, clock, metrics); });
}

void FileAudioSource::stop() { stop_.request_stop(); }

void FileAudioSource::run(const std::stop_token& stop, AudioRing& ring, SessionClock& clock,
                          PipelineMetrics& metrics) {
  const std::span<const float> pcm(pcm_);
  for (std::size_t begin = 0; begin < pcm.size() && !stop.stop_requested();
       begin += kAudioBlockSamples) {
    const auto block = pcm.subspan(begin, std::min(kAudioBlockSamples, pcm.size() - begin));
    if (speed_) {
      const auto block_end = static_cast<double>(begin + block.size());
      wait_for_due_time(block_end * kMillisPerSecond / kSampleRate / *speed_, clock,
                        metrics.audio_late);
    }
    if (ring.write(block)) {
      metrics.audio_dropped_samples.fetch_add(block.size(), std::memory_order_relaxed);
    }
    const std::size_t end = begin + block.size();
    metrics.audio_end_ms.store(sample_to_ms(static_cast<std::int64_t>(end)),
                               std::memory_order_relaxed);
  }
  ring.close();
}

}  // namespace democue
