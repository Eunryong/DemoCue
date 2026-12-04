#pragma once

#include <array>
#include <filesystem>
#include <opencv2/core.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "democue/engine.h"
#include "models.h"

namespace democue::daemon::fakes {

// What the fake OCR reads on a keyframe: the texts of the screen whose colour is nearest the
// keyframe's mean, one block per text, one line each. Neighbouring screens differ in gray level by
// more than the vision worker's change_pixel_delta, so each change is a cut.
struct FakeScreen {
  cv::Scalar bgr;
  std::vector<std::string_view> texts;
};
extern const std::array<FakeScreen, 3> kFakeScreens;

// The fake OCR, a fake transcriber that hears one fixed word in each voiced segment, and a
// tagger that tags it as Kiwi does.
Engines fake_engines();

// Loads fake_engines(), or throws as a broken model would when the model directory holds a file
// named kFailLoadMarker.
inline constexpr std::string_view kFailLoadMarker = "fail-load";
Engines load_fake_engines(const ModelFiles& files, const std::string& /*language*/);

// A video cycling through kFakeScreens, `seconds_per_screen` each, and a WAV of 16 kHz tone bursts
// the VAD hears as speech.
void write_screens_video(const std::filesystem::path& path, double seconds_per_screen);
void write_tone_bursts(const std::filesystem::path& path);

}  // namespace democue::daemon::fakes
