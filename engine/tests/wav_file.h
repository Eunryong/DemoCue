#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <string_view>

namespace democue::test {

namespace wav_detail {

inline void put_tag(std::ofstream& out, std::string_view tag) {
  out.write(tag.data(), static_cast<std::streamsize>(tag.size()));
}

template <typename T>
void put(std::ofstream& out, T value) {
  out.write(reinterpret_cast<const char*>(&value), sizeof value);  // NOLINT: raw little-endian
}

}  // namespace wav_detail

// Writes mono 16-bit PCM `samples` at `rate` as a WAV file.
inline void write_wav(const std::filesystem::path& path, std::uint32_t rate,
                      std::span<const std::int16_t> samples) {
  using wav_detail::put;
  using wav_detail::put_tag;
  constexpr std::uint16_t kChannels = 1;
  constexpr std::uint16_t kBytesPerFrame = sizeof(std::int16_t);
  constexpr std::uint16_t kBits = kBytesPerFrame * 8;
  constexpr std::uint32_t kFmtSize = 16;
  constexpr std::uint16_t kPcm = 1;
  constexpr std::uint32_t kHeaderRest = 36;
  const auto data_size = static_cast<std::uint32_t>(samples.size() * kBytesPerFrame);
  std::ofstream out(path, std::ios::binary);
  put_tag(out, "RIFF");
  put(out, kHeaderRest + data_size);
  put_tag(out, "WAVEfmt ");
  put(out, kFmtSize);
  put(out, kPcm);
  put(out, kChannels);
  put(out, rate);
  put(out, rate * kBytesPerFrame);
  put(out, kBytesPerFrame);
  put(out, kBits);
  put_tag(out, "data");
  put(out, data_size);
  for (const std::int16_t sample : samples) {
    put(out, sample);
  }
}

}  // namespace democue::test
