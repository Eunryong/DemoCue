#pragma once

#include <span>
#include <vector>

#include "democue/speech.h"

namespace democue::compare {

// The words of the finals cut into heard sentences, the unit comparison 1 already skips over
// (align.cpp): a sentence ends at the end of a final, at . ? !, or at a polite sentence ending.
std::vector<std::vector<Word>> heard_sentences(std::span<const Utterance> finals);

}  // namespace democue::compare
