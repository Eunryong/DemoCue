#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

#include "democue/engine.h"

namespace democue::daemon {

// The stage 4 and 5 models `start` and `analyze` load from one directory (`--model-dir`, else
// default_model_dir). scripts/models.txt fetches them; a test fails when a name here is missing
// there.
inline constexpr std::string_view kOcrDetFile = "ch_PP-OCRv4_det_mobile.onnx";
inline constexpr std::string_view kOcrRecFile = "korean_PP-OCRv5_rec_mobile.onnx";
inline constexpr std::string_view kOcrDictFile = "ppocrv5_korean_dict.txt";
inline constexpr std::string_view kAsrFile = "ggml-large-v3-turbo-q5_0.bin";
// Built locally by scripts/export_picture_model.py; there is no download (picture-encoder.md).
inline constexpr std::string_view kPictureFile = "picture_pe_core_b16.onnx";
// Kiwi's model directory (D-7), unpacked from its release archive.
inline constexpr std::string_view kKiwiDir = "kiwi";

struct ModelFiles {
  std::filesystem::path dir;
  std::filesystem::path det;
  std::filesystem::path rec;
  std::filesystem::path dict;
  std::filesystem::path whisper;
  std::filesystem::path picture;
  std::filesystem::path kiwi;
};

ModelFiles model_files(const std::filesystem::path& dir);

// The model directory when a request names none: `env` ($DEMOCUE_MODEL_DIR) if set and not empty,
// else <exe_dir>/../share/democue/models if it exists (an installed democued), else `build_dir`
// (the source tree's models/ that the build recorded).
std::filesystem::path default_model_dir(const char* env, const std::filesystem::path& exe_dir,
                                        const std::filesystem::path& build_dir);

// The model boundary (CONTRIBUTING.md 5): ONNX Runtime and whisper in democued, fakes in the test
// daemon. The string is the narration's language (--lang). Throws when a model cannot be loaded.
using LoadEngines = std::function<Engines(const ModelFiles&, const std::string&)>;

// The real OCR and ASR engines and Kiwi from `files`, whisper hearing `language`.
Engines load_models(const ModelFiles& files, const std::string& language);

}  // namespace democue::daemon
