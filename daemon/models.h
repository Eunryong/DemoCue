#pragma once

#include <filesystem>
#include <functional>
#include <string_view>

#include "democue/engine.h"

namespace democue::daemon {

// The stage 4 and 5 models `start` loads (design.md 8.2 takes no model paths). scripts/models.txt
// fetches them; a test fails when a name here is missing there.
inline constexpr std::string_view kOcrDetFile = "ch_PP-OCRv4_det_mobile.onnx";
inline constexpr std::string_view kOcrRecFile = "korean_PP-OCRv5_rec_mobile.onnx";
inline constexpr std::string_view kOcrDictFile = "ppocrv5_korean_dict.txt";
inline constexpr std::string_view kAsrFile = "ggml-large-v3-turbo-q5_0.bin";

struct ModelFiles {
  std::filesystem::path dir;
  std::filesystem::path det;
  std::filesystem::path rec;
  std::filesystem::path dict;
  std::filesystem::path whisper;
};

ModelFiles model_files(const std::filesystem::path& dir);

// The model boundary (CONTRIBUTING.md 5): ONNX Runtime and whisper in democued, fakes in the test
// daemon. Throws when a model cannot be loaded.
using LoadEngines = std::function<Engines(const ModelFiles&)>;

// The real OCR and ASR engines from `files`.
Engines load_models(const ModelFiles& files);

}  // namespace democue::daemon
