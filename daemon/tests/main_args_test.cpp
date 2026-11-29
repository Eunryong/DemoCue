#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "democue_test/temp_path.h"

namespace {

namespace fs = std::filesystem;

// What democued writes to stderr for `dev analyze` with this offset and inputs that do not
// exist. usage_error() prints "usage:" exactly when it exits 2.
std::string analyze_stderr(const std::string& offset_ms) {
  const fs::path err = democue::test::unique_temp_path("stderr");
  const std::string command =
      std::string(DEMOCUED) +
      " dev analyze --video none.mp4 --tts-audio none.wav --tts-offset-ms " + offset_ms +
      " --out none --det x --rec x --dict x --model x 2> " + err.string();
  // NOLINTNEXTLINE(bugprone-command-processor,cert-env33-c): runs democued as a user would
  EXPECT_NE(std::system(command.c_str()), 0);
  std::ifstream in(err);
  std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  in.close();
  fs::remove(err);
  return text;
}

// A huge offset made the audio source allocate that much leading silence before anything ran.
TEST(DemocuedArgsTest, OffsetBeyondAnHourIsAnArgumentError) {
  EXPECT_TRUE(analyze_stderr("3600001").starts_with("usage:"));
  EXPECT_TRUE(analyze_stderr("-3600001").starts_with("usage:"));
  EXPECT_TRUE(analyze_stderr("-9223372036854775808").starts_with("usage:"));
  EXPECT_FALSE(analyze_stderr("3600000").starts_with("usage:"));
}

}  // namespace
