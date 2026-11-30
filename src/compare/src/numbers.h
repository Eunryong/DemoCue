#pragma once

#include <string>
#include <vector>

namespace democue::compare {

// Rewrites number readings in cleaned words to ASCII digits plus a canonical counter (D-7).
// Digits produced from a numeral stay in the word the numeral started in.
void unify_numbers(std::vector<std::u32string>& words);

}  // namespace democue::compare
