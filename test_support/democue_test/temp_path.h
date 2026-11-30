#pragma once

#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <string>

namespace democue::test {

// A temp path no other running test can share: ctest runs each test as its own process in
// parallel, and other worktrees on this machine use the same temp directory.
inline std::filesystem::path unique_temp_path(const std::string& stem) {
  const auto* info = testing::UnitTest::GetInstance()->current_test_info();
  return std::filesystem::temp_directory_path() /
         ("democue_" + stem + '_' + info->test_suite_name() + '.' + info->name() + '_' +
          std::to_string(getpid()));
}

// A path short enough for a Unix socket two levels below it (macOS sun_path: 104 bytes), which
// unique_temp_path under macOS's long $TMPDIR is not. Unique per test process and call.
inline std::filesystem::path short_temp_path() {
  static int calls = 0;
  return std::filesystem::path("/tmp") /
         ("dcq-" + std::to_string(getpid()) + '-' + std::to_string(calls++));
}

}  // namespace democue::test
