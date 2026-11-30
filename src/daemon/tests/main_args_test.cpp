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

// A run clears <out>/script.txt before it starts, so a script given from there was deleted and
// the copy failed only after the whole pipeline had run.
TEST(DemocuedArgsTest, ScriptInsideTheOutputDirectoryIsAnArgumentError) {
  const fs::path out = democue::test::unique_temp_path("out");
  fs::create_directories(out);
  const fs::path script = out / "script.txt";
  std::ofstream(script) << "검색창에 목적지를 입력해요.\n";
  const fs::path err = democue::test::unique_temp_path("stderr");
  const std::string command =
      std::string(DEMOCUED) + " dev analyze --video none.mp4 --script-file " + script.string() +
      " --out " + out.string() + " --det x --rec x --dict x --model x 2> " + err.string();
  // NOLINTNEXTLINE(bugprone-command-processor,cert-env33-c): runs democued as a user would
  EXPECT_NE(std::system(command.c_str()), 0);
  std::ifstream in(err);
  const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  in.close();
  EXPECT_TRUE(text.starts_with("usage:"));
  EXPECT_TRUE(fs::exists(script));
  fs::remove(err);
  fs::remove_all(out);
}

}  // namespace
