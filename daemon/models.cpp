#include "models.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>

#include "democue/asr.h"
#include "democue/engine.h"
#include "democue/ocr.h"

namespace democue::daemon {

ModelFiles model_files(const std::filesystem::path& dir) {
  return {
      .dir = dir,
      .det = dir / kOcrDetFile,
      .rec = dir / kOcrRecFile,
      .dict = dir / kOcrDictFile,
      .whisper = dir / kAsrFile,
  };
}

Engines load_models(const ModelFiles& files) {
  for (const auto* file : {&files.det, &files.rec, &files.dict, &files.whisper}) {
    if (!std::filesystem::exists(*file)) {
      throw std::runtime_error("missing model file " + file->string() +
                               "; run scripts/fetch_models.sh");
    }
  }
  // Shared because std::function copies its callable; the copies all decode with one model.
  const auto whisper = std::make_shared<WhisperModel>(files.whisper);
  return {
      .ocr = std::make_unique<OnnxRuntimeOcrEngine>(OcrModelPaths{
          .detector = files.det,
          .recognizer = files.rec,
          .dictionary = files.dict,
      }),
      .transcribe = [whisper](
                        std::span<const float> pcm,
                        std::int64_t origin_ms) { return whisper->transcribe(pcm, origin_ms); },
  };
}

}  // namespace democue::daemon
