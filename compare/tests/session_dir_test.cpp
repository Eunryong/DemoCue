#include "democue/compare/session_dir.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/speech.h"
#include "democue_test/temp_path.h"

namespace democue::compare {
namespace {

namespace fs = std::filesystem;

fs::path fixture() { return fs::path(DEMOCUE_FIXTURES) / "a-20261128-123600"; }

// A copy of the fixture session named after the running test, removed before and after it.
class SessionCopy {
 public:
  SessionCopy() {
    path_ = test::unique_temp_path("session");
    fs::remove_all(path_);
    fs::copy(fixture(), path_);
  }
  SessionCopy(const SessionCopy&) = delete;
  SessionCopy& operator=(const SessionCopy&) = delete;
  SessionCopy(SessionCopy&&) = delete;
  SessionCopy& operator=(SessionCopy&&) = delete;
  ~SessionCopy() { fs::remove_all(path_); }

  [[nodiscard]] const fs::path& path() const { return path_; }
  void write(const std::string& file, const std::string& text) const {
    std::ofstream(path_ / file) << text;
  }

 private:
  fs::path path_;
};

// The message of the std::runtime_error that read_session_dir throws, or "" if it does not.
std::string read_error(const fs::path& dir) {
  try {
    read_session_dir(dir);
  } catch (const std::runtime_error& e) {
    return e.what();
  }
  return "";
}

TEST(SessionDirTest, ReadsScenesWithTheirOcrState) {
  const SessionDir session = read_session_dir(fixture());
  EXPECT_EQ(session.session_id, "a-20261128-123600");
  const std::vector<Scene>& scenes = session.snapshot.scenes;
  ASSERT_EQ(scenes.size(), 3U);
  EXPECT_EQ(scenes.at(0).t_start_ms, 0);
  EXPECT_EQ(scenes.at(0).t_end_ms, 4000);
  const auto& ocr = std::get<OcrResult>(scenes.at(0).ocr);
  EXPECT_EQ(ocr.image_w, 1280);
  EXPECT_EQ(ocr.image_h, 720);
  ASSERT_EQ(ocr.blocks.size(), 2U);
  EXPECT_EQ(ocr.blocks.at(0).text, "도착 \"5분\"");
  EXPECT_FLOAT_EQ(ocr.blocks.at(0).confidence, 0.981F);
  // Corners at x 10.5 to 110 and y 20 to 44.2: the box encloses them in whole pixels.
  const Box box = ocr.blocks.at(0).box;
  EXPECT_EQ(box.x, 10);
  EXPECT_EQ(box.y, 20);
  EXPECT_EQ(box.w, 100);
  EXPECT_EQ(box.h, 25);
  EXPECT_EQ(scenes.at(1).scene_id, 1);
  EXPECT_EQ(scenes.at(1).t_end_ms, 5200);
  EXPECT_EQ(std::get<NoOcr>(scenes.at(1).ocr), NoOcr::kDropped);
  // The last scene never became stable and ends with the media.
  EXPECT_EQ(scenes.at(2).t_end_ms, 9000);
  EXPECT_EQ(std::get<NoOcr>(scenes.at(2).ocr), NoOcr::kUnstable);
}

// `--log-dir .` names the directory "."; the session is still the directory it stands for.
TEST(SessionDirTest, SessionIdIsTheDirectoryADotPathStandsFor) {
  EXPECT_EQ(read_session_dir(fixture() / ".").session_id, "a-20261128-123600");
  EXPECT_EQ(read_session_dir(fixture() / "").session_id, "a-20261128-123600");
}

TEST(SessionDirTest, ReadsFinalUtterancesOnly) {
  const SessionDir session = read_session_dir(fixture());
  ASSERT_EQ(session.snapshot.finals.size(), 1U);
  const Utterance& u = session.snapshot.finals.at(0);
  EXPECT_EQ(u.t_start_ms, 600);
  EXPECT_EQ(u.t_end_ms, 2400);
  EXPECT_EQ(u.text, "도착 5분");
  EXPECT_FLOAT_EQ(u.avg_prob, 0.375F);
  EXPECT_TRUE(u.degraded);
  EXPECT_TRUE(u.final.has_value());
  ASSERT_EQ(u.words.size(), 2U);
  EXPECT_EQ(u.words.at(1).text, "5분");
  EXPECT_EQ(u.words.at(1).t_start_ms, 1100);
  EXPECT_EQ(u.words.at(1).t_end_ms, 1500);
  EXPECT_FLOAT_EQ(u.words.at(1).prob, 0.25F);
}

TEST(SessionDirTest, SumsEveryDropCounterOfTheSummary) {
  const SessionDir session = read_session_dir(fixture());
  EXPECT_EQ(session.wall_time_ms, 4500);
  EXPECT_EQ(session.media_end_ms, 9000);
  // frames 1 + log 2 + OCR superseded 1 + audio samples 320 + ASR skipped 500 ms; skipped
  // partials are not dropped work.
  EXPECT_EQ(session.dropped_total, 824U);
  EXPECT_EQ(session.asr_gap_ms, 500);
}

TEST(SessionDirTest, ReadsTheAnalyzeInputsAndSkipsBlankScriptLines) {
  const SessionDir session = read_session_dir(fixture());
  ASSERT_TRUE(session.input.has_value());
  const AnalyzeInput input = session.input.value_or(AnalyzeInput{});
  EXPECT_EQ(input.video, "demo.mp4");
  EXPECT_TRUE(input.tts_audio);
  EXPECT_EQ(input.tts_offset_ms, 1200);
  EXPECT_EQ(session.script,
            (std::vector<std::string>{"도착까지 5분 남았습니다", "배터리는 80%입니다"}));
}

TEST(SessionDirTest, WrittenAnalyzeInputsReadBack) {
  constexpr std::int64_t kOffsetMs = -300;
  const SessionCopy session;
  fs::remove(session.path() / "analyze.json");
  fs::remove(session.path() / "script.txt");
  EXPECT_FALSE(read_session_dir(session.path()).input.has_value());

  const fs::path script = session.path().parent_path() / "democue_script_for_write_test.txt";
  std::ofstream(script) << "한 줄\n";
  write_analyze_inputs(session.path(),
                       {.video = "a.mp4", .tts_audio = false, .tts_offset_ms = kOffsetMs}, script);
  fs::remove(script);
  const SessionDir read = read_session_dir(session.path());
  ASSERT_TRUE(read.input.has_value());
  const AnalyzeInput input = read.input.value_or(AnalyzeInput{});
  EXPECT_EQ(input.video, "a.mp4");
  EXPECT_FALSE(input.tts_audio);
  EXPECT_EQ(input.tts_offset_ms, kOffsetMs);
  EXPECT_EQ(read.script, std::vector<std::string>{"한 줄"});
}

// The fixture directory holds a script.txt; an analysis without a script must not inherit it.
TEST(SessionDirTest, AnalysisWithoutAScriptDropsAnEarlierScript) {
  const SessionCopy session;
  ASSERT_FALSE(read_session_dir(session.path()).script.empty());
  write_analyze_inputs(session.path(), {.video = "a.mp4", .tts_audio = false, .tts_offset_ms = 0},
                       std::nullopt);
  EXPECT_TRUE(read_session_dir(session.path()).script.empty());
}

// A pipeline run rewrites the logs, so a later report must not read an earlier analysis's inputs,
// even when the run fails before it saves its own. Removing twice is not an error.
TEST(SessionDirTest, RemovedAnalyzeInputsDoNotReadBack) {
  const SessionCopy session;
  remove_analyze_inputs(session.path());
  remove_analyze_inputs(session.path());
  const SessionDir read = read_session_dir(session.path());
  EXPECT_FALSE(read.input.has_value());
  EXPECT_TRUE(read.script.empty());
}

TEST(SessionDirTest, MalformedLineIsNamedByFileAndLine) {
  const SessionCopy session;
  session.write("scenes.jsonl", "{\"event\":\"scene_start\",\"scene_id\":0,\"t_ms\":0}\n{oops\n");
  EXPECT_NE(read_error(session.path()).find("scenes.jsonl:2:"), std::string::npos);
}

// A script saved as EUC-KR ("한글") cannot go into report.json; say so naming the file and line.
TEST(SessionDirTest, NonUtf8ScriptLineIsNamedByFileAndLine) {
  const SessionCopy session;
  session.write("script.txt", "ok\n\xC7\xD1\xB1\xDB\n");
  EXPECT_NE(read_error(session.path()).find("script.txt:2:"), std::string::npos);
}

TEST(SessionDirTest, OcrForAnUnknownSceneIsMalformed) {
  const SessionCopy session;
  session.write("scenes.jsonl",
                R"({"event":"scene_ocr","scene_id":7,"ocr_status":"dropped","reason":"queue_full"})"
                "\n");
  const std::string error = read_error(session.path());
  EXPECT_NE(error.find("scenes.jsonl:1:"), std::string::npos) << error;
  EXPECT_NE(error.find("unknown scene 7"), std::string::npos) << error;
}

TEST(SessionDirTest, MissingFieldIsNamedByFile) {
  const SessionCopy session;
  session.write("summary.json", R"({"duration_ms":1,"counts":{}})");
  EXPECT_NE(read_error(session.path()).find("summary.json"), std::string::npos);
}

TEST(SessionDirTest, MissingFileIsNamed) {
  const SessionCopy session;
  fs::remove(session.path() / "utterances.jsonl");
  EXPECT_NE(read_error(session.path()).find("utterances.jsonl"), std::string::npos);
}

// read_thresholds of a file holding `json`, named after the running test and removed afterwards.
Thresholds thresholds_from(const std::string& json) {
  const fs::path file = test::unique_temp_path("thresholds") += ".json";
  std::ofstream(file) << json;
  try {
    const Thresholds t = read_thresholds(file);
    fs::remove(file);
    return t;
  } catch (...) {
    fs::remove(file);
    throw;
  }
}

TEST(ThresholdsTest, ReplacesOnlyTheGivenFields) {
  const Thresholds t = thresholds_from(R"({"sync": 0.6, "window_ms": 2000})");
  EXPECT_DOUBLE_EQ(t.sync, 0.6);
  EXPECT_EQ(t.window_ms, 2000);
  EXPECT_DOUBLE_EQ(t.term_match, kThresholds.term_match);
  EXPECT_EQ(t.dtw_report_ms, kThresholds.dtw_report_ms);
}

TEST(ThresholdsTest, TurnsOnCountMismatch) {
  EXPECT_FALSE(kThresholds.count_mismatch);
  EXPECT_TRUE(thresholds_from(R"({"count_mismatch": true})").count_mismatch);
  EXPECT_THROW(thresholds_from(R"({"count_mismatch": 1})"), std::runtime_error);
}

TEST(ThresholdsTest, AcceptsAnIntegerForAFractionalField) {
  EXPECT_DOUBLE_EQ(thresholds_from(R"({"coverage": 1})").coverage, 1.0);
}

TEST(ThresholdsTest, RejectsAnUnknownKey) {
  EXPECT_THROW(thresholds_from(R"({"sinc": 0.6})"), std::runtime_error);
}

TEST(ThresholdsTest, RejectsAWrongType) {
  EXPECT_THROW(thresholds_from(R"({"window_ms": 1.5})"), std::runtime_error);
  EXPECT_THROW(thresholds_from(R"({"sync": "0.6"})"), std::runtime_error);
  EXPECT_THROW(thresholds_from(R"([0.6])"), std::runtime_error);
}

}  // namespace
}  // namespace democue::compare
