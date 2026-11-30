#include "models.h"

#include <filesystem>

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

}  // namespace democue::daemon
