#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <span>

#include "democue/speech.h"

struct kiwi_s;  // kiwi/capi.h stays out of public headers

namespace democue {

// Kiwi, the Korean morphological analyzer of D-7, on the content nouns of heard words.
class KiwiTagger {
 public:
  // Loads the model directory (Kiwi's release models/cong/base). Throws std::runtime_error if
  // loading fails.
  explicit KiwiTagger(const std::filesystem::path& model_dir);

  // Replaces each word's nouns with the runs of NNG, NNP, SL and SH morphemes Kiwi finds inside
  // it, from one analysis of the words joined by spaces. Throws std::runtime_error if Kiwi fails.
  void tag(std::span<Word> words) const;

 private:
  struct Close {
    void operator()(kiwi_s* kiwi) const;
  };
  std::unique_ptr<kiwi_s, Close> kiwi_;
};

// Fills Word::nouns of a final's words: KiwiTagger in democued, a fake or nothing in tests (the
// model is the mock boundary, CONTRIBUTING.md 5).
using TagNouns = std::function<void(std::span<Word>)>;

}  // namespace democue
