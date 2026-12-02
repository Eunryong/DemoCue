#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "democue_test/temp_path.h"

namespace {

namespace fs = std::filesystem;

// What `democued <args>` writes to stderr when it fails, as every call here does: the inputs do
// not exist. usage_error() prints "usage:" exactly when it exits 2.
std::string democued_stderr(const std::string& args) {
  const fs::path err = democue::test::unique_temp_path("stderr");
  const std::string command = std::string(DEMOCUED) + ' ' + args + " 2> " + err.string();
  // NOLINTNEXTLINE(bugprone-command-processor,cert-env33-c): runs democued as a user would
  EXPECT_NE(std::system(command.c_str()), 0);
  std::ifstream in(err);
  std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  in.close();
  fs::remove(err);
  return text;
}

std::string analyze_stderr(const std::string& offset_ms) {
  return democued_stderr("dev analyze --video none.mp4 --tts-audio none.wav --tts-offset-ms " +
                         offset_ms + " --out none --det x --rec x --dict x --picture x --model x");
}

// An audio-only run needs only the whisper model; the OCR models come all together or not at all,
// and a run needs one of the two.
TEST(DemocuedArgsTest, DevRunTakesTheVideoModelsOnlyForTheVideoPath) {
  const std::string run =
      "dev run --input none.wav --log-dir " + democue::test::unique_temp_path("log").string();
  EXPECT_FALSE(democued_stderr(run + " --model x").starts_with("usage:"));
  EXPECT_FALSE(
      democued_stderr(run + " --det x --rec x --dict x --picture x").starts_with("usage:"));
  // The picture model scores the OCR keyframes, so the video path needs all four.
  EXPECT_TRUE(democued_stderr(run + " --det x --rec x --dict x").starts_with("usage:"));
  EXPECT_TRUE(democued_stderr(run).starts_with("usage:"));
  EXPECT_TRUE(democued_stderr(run + " --det x --model x").starts_with("usage:"));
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
  const std::string command = std::string(DEMOCUED) +
                              " dev analyze --video none.mp4 --script-file " + script.string() +
                              " --out " + out.string() +
                              " --det x --rec x --dict x --picture x --model x 2> " + err.string();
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
