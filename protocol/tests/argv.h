#pragma once

#include <ranges>
#include <string_view>
#include <vector>

namespace democue::test {

// The argv of "democue <line>", split at spaces; an empty line names no command.
inline std::vector<std::string_view> argv_of(std::string_view line) {
  std::vector<std::string_view> argv{"democue"};
  for (const auto word : std::views::split(line, ' ')) {
    if (!line.empty()) {
      argv.emplace_back(word.begin(), word.end());
    }
  }
  return argv;
}

}  // namespace democue::test
