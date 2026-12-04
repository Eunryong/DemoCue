#include "models.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>

#include "democue/asr.h"
#include "democue/engine.h"
#include "democue/morphs.h"
#include "democue/ocr.h"
#include "democue/picture.h"
#include "democue/speech.h"

namespace democue::daemon {

ModelFiles model_files(const std::filesystem::path& dir) {
  return {
      .dir = dir,
      .det = dir / kOcrDetFile,
      .rec = dir / kOcrRecFile,
      .dict = dir / kOcrDictFile,
      .whisper = dir / kAsrFile,
      .picture = dir / kPictureFile,
      .kiwi = dir / kKiwiDir,
  };
}

std::filesystem::path default_model_dir(const char* env, const std::filesystem::path& exe_dir,
                                        const std::filesystem::path& build_dir) {
  if (env != nullptr && *env != '\0') {
    return env;
  }
  std::error_code ec;
  if (const auto installed = exe_dir.parent_path() / "share" / "democue" / "models";
      std::filesystem::is_directory(installed, ec)) {
    return installed;
  }
  return build_dir;
}

Engines load_models(const ModelFiles& files, const std::string& language) {
  for (const auto* file : {&files.det, &files.rec, &files.dict, &files.whisper, &files.kiwi}) {
    if (!std::filesystem::exists(*file)) {
      throw std::runtime_error("missing model file " + file->string() +
                               "; run scripts/fetch_models.sh");
    }
  }
  if (!std::filesystem::exists(files.picture)) {
    throw std::runtime_error("missing model file " + files.picture.string() +
                             "; run scripts/export_picture_model.py");
  }
  // Shared because std::function copies its callable; the copies all use one model.
  const auto whisper = std::make_shared<WhisperModel>(files.whisper, language);
  const auto kiwi = std::make_shared<const KiwiTagger>(files.kiwi);
  return {
      .ocr = std::make_unique<OnnxRuntimeOcrEngine>(OcrModelPaths{
          .detector = files.det,
          .recognizer = files.rec,
          .dictionary = files.dict,
      }),
      .picture = std::make_unique<OnnxRuntimePictureEncoder>(files.picture),
      .transcribe = [whisper](
                        std::span<const float> pcm,
                        std::int64_t origin_ms) { return whisper->transcribe(pcm, origin_ms); },
      .tag_morphs = [kiwi](std::span<Word> words) { kiwi->tag(words); },
  };
}

}  // namespace democue::daemon
