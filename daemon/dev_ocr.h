#pragma once

#include <filesystem>
#include <optional>

namespace democue::dev {

struct DevOcrArgs {
  std::filesystem::path images;
  std::filesystem::path labels;
  std::filesystem::path detector;
  std::filesystem::path recognizer;
  std::filesystem::path dictionary;
  std::optional<std::filesystem::path> dump;  // per-image OCR blocks, for reading failures by eye
};

// Runs OCR on every labeled image and prints per-image scores and a summary to stdout.
// Throws on unreadable inputs or unusable models.
void run_dev_ocr(const DevOcrArgs& args);

}  // namespace democue::dev
