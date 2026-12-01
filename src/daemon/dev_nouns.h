#pragma once

#include <filesystem>
#include <vector>

#include "democue/nouns.h"

namespace democue::dev {

// Tags the words of every final in <dir>/utterances.jsonl again with `tag` and rewrites the file in
// place, so a log can be scored with ASR held fixed and only the nouns (D-7) changed. Other lines
// and fields keep their values. Returns each final's tagging time in ms. Throws naming the file
// and line on unreadable or malformed input.
std::vector<double> retag_nouns(const std::filesystem::path& dir, const TagNouns& tag);

// retag_nouns with Kiwi's model in `kiwi`; prints the finals tagged and the tagging time.
void run_dev_nouns(const std::filesystem::path& dir, const std::filesystem::path& kiwi);

}  // namespace democue::dev
