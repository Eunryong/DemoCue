#include "democue/compare/session_dir.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/protocol/time.h"
#include "democue/shared/report_names.h"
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
  EXPECT_TRUE(ocr.pictures.empty());  // the fixture predates picture scoring
  EXPECT_EQ(scenes.at(1).scene_id, 1);
  EXPECT_EQ(scenes.at(1).t_end_ms, 5200);
  EXPECT_EQ(std::get<NoOcr>(scenes.at(1).ocr), NoOcr::kDropped);
  // The last scene never became stable and ends with the media.
  EXPECT_EQ(scenes.at(2).t_end_ms, 9000);
  EXPECT_EQ(std::get<NoOcr>(scenes.at(2).ocr), NoOcr::kUnstable);
}

TEST(SessionDirTest, ReadsThePictureScoresOfAnOcrLine) {
  const SessionCopy copy;
  copy.write("scenes.jsonl",
             R"({"event":"scene_start","scene_id":0,"t_ms":0,"transition":"start",)"
             R"("transition_score":{"diff_ratio":0,"window_diff_ratio":0}})"
             "\n"
             R"({"event":"scene_ocr","scene_id":0,"ocr_status":"ready","t_ms":100,)"
             R"("keyframe_t_ms":0,"image":[1280,720],"detect_ms":1,"recognize_ms":1,)"
             R"("picture_ms":1,"blocks":[],"pictures":[{"class":"map","score":0.2446,)"
             R"("box":[80,60,137,77]}]})"
             "\n");
  const SessionDir session = read_session_dir(copy.path());
  const auto& ocr = std::get<OcrResult>(session.snapshot.scenes.at(0).ocr);
  ASSERT_EQ(ocr.pictures.size(), 1U);
  EXPECT_EQ(ocr.pictures.at(0).cls, "map");
  EXPECT_FLOAT_EQ(ocr.pictures.at(0).score, 0.2446F);
  EXPECT_EQ(ocr.pictures.at(0).box.x, 80);
  EXPECT_EQ(ocr.pictures.at(0).box.h, 77);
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

// Logs written before Kiwi tagging (D-7) have no "morphs"; their words give no terms.
TEST(SessionDirTest, AWordWithoutMorphsHasNone) {
  const SessionCopy session;
  session.write("utterances.jsonl",
                R"({"event":"utterance","utterance_id":0,"status":"final","t_start_ms":600,)"
                R"("t_end_ms":2400,"text":"도착 매출을","words":[)"
                R"({"text":"도착","t_start_ms":640,"t_end_ms":1000,"prob":0.5},)"
                R"({"text":"매출을","t_start_ms":1100,"t_end_ms":1500,"prob":0.5,)"
                R"("morphs":[["매출","NNG",0,2],["을","JKO",2,3]]}],)"
                R"("avg_prob":0.5,"degraded":false,"asr_latency_ms":null,"decode_ms":251})"
                "\n");
  const std::vector<Utterance> finals = read_session_dir(session.path()).snapshot.finals;
  ASSERT_EQ(finals.size(), 1U);
  ASSERT_EQ(finals.at(0).words.size(), 2U);
  EXPECT_TRUE(finals.at(0).words.at(0).morphs.empty());
  EXPECT_EQ(finals.at(0).words.at(1).morphs,
            (std::vector<Morph>{{.form = "매출", .tag = "NNG", .begin = 0, .end = 2},
                                {.form = "을", .tag = "JKO", .begin = 2, .end = 3}}));
}

// A morpheme's span counts code points of its word; one ending before it starts is no span.
TEST(SessionDirTest, AMorphemeWithoutASpanIsNamed) {
  const SessionCopy session;
  session.write("utterances.jsonl",
                R"({"event":"utterance","utterance_id":0,"status":"final","t_start_ms":600,)"
                R"("t_end_ms":2400,"text":"매출을","words":[)"
                R"({"text":"매출을","t_start_ms":1100,"t_end_ms":1500,"prob":0.5,)"
                R"("morphs":[["매출","NNG",2,0]]}],)"
                R"("avg_prob":0.5,"degraded":false,"asr_latency_ms":null,"decode_ms":251})"
                "\n");
  const std::string error = read_error(session.path());
  EXPECT_NE(error.find("utterances.jsonl:1"), std::string::npos) << error;
  EXPECT_NE(error.find("no span"), std::string::npos) << error;
}

TEST(SessionDirTest, SumsEveryDropCounterOfTheSummary) {
  const SessionDir session = read_session_dir(fixture());
  ASSERT_TRUE(session.summary.has_value());
  const SessionSummary summary = session.summary.value_or(SessionSummary{});
  EXPECT_EQ(summary.wall_time_ms, 4500);
  EXPECT_EQ(session.media_end_ms, 9000);
  // frames 1 + log 2 + OCR superseded 1 + audio samples 320 + ASR skipped 500 ms; skipped
  // partials are not dropped work.
  EXPECT_EQ(summary.dropped_total, 824U);
  EXPECT_EQ(summary.asr_gap_ms, 500);
}

// A running session has no summary.json yet; its media ends at the latest logged time, here the
// start of scene 2, after the last utterance.
TEST(SessionDirTest, LiveLogWithoutSummaryEndsAtItsLastEvent) {
  const SessionCopy session;
  fs::remove(session.path() / "summary.json");
  const SessionDir read = read_session_dir(session.path());
  EXPECT_FALSE(read.summary.has_value());
  EXPECT_EQ(read.media_end_ms, 5200);
  EXPECT_EQ(read.snapshot.scenes.back().t_end_ms, 5200);
}

TEST(SessionDirTest, LiveLogEndsAtALaterUtterance) {
  const SessionCopy session;
  fs::remove(session.path() / "summary.json");
  std::ofstream(session.path() / "utterances.jsonl", std::ios::app)
      << R"({"event":"utterance","utterance_id":1,"status":"partial","t_start_ms":6000,)"
         R"("t_end_ms":6400,"text":"배","words":[],"avg_prob":0,"degraded":false,)"
         R"("asr_latency_ms":null,"decode_ms":null})"
      << '\n';
  EXPECT_EQ(read_session_dir(session.path()).media_end_ms, 6400);
}

// The live writer may be mid-line when the report reads the file.
TEST(SessionDirTest, LastLineWithoutItsNewlineIsLeftOut) {
  const SessionCopy session;
  std::ofstream(session.path() / "utterances.jsonl", std::ios::app)
      << R"({"event":"utterance","utterance_id":1,"status":"final","t_sta)";
  std::ofstream(session.path() / "scenes.jsonl", std::ios::app)
      << R"({"event":"scene_start","scene_id":3,"t_ms":6000,"transition":"cut"})";
  const SessionDir read = read_session_dir(session.path());
  EXPECT_EQ(read.snapshot.finals.size(), 1U);
  EXPECT_EQ(read.snapshot.scenes.size(), 3U);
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

// A run that fails before it writes its own logs and summary must leave nothing of an earlier run
// to be read as its result (a stale summary.json made a failed run look finished). Removing twice
// is not an error, and session.json stays.
TEST(SessionDirTest, RemovingRunOutputsLeavesOnlySessionJson) {
  const SessionCopy session;
  session.write("report.json", "{}\n");
  session.write("session.json", "{}\n");
  remove_run_outputs(session.path());
  remove_run_outputs(session.path());
  std::vector<std::string> left;
  for (const auto& entry : fs::directory_iterator(session.path())) {
    left.push_back(entry.path().filename().string());
  }
  EXPECT_EQ(left, std::vector<std::string>{"session.json"});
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

// Under real-time backpressure the log may drop a scene_start (log_dropped) and keep its OCR.
TEST(SessionDirTest, OcrForAnUnknownSceneIsSkippedAndCounted) {
  const SessionCopy session;
  std::ofstream(session.path() / "scenes.jsonl", std::ios::app)
      << R"({"event":"scene_ocr","scene_id":7,"ocr_status":"dropped","reason":"queue_full"})"
      << '\n';
  const SessionDir read = read_session_dir(session.path());
  EXPECT_EQ(read.ocr_skipped_scenes, 1U);
  EXPECT_EQ(read.snapshot.scenes.size(), 3U);
  EXPECT_EQ(read_session_dir(fixture()).ocr_skipped_scenes, 0U);
}

TEST(SessionDirTest, SessionJsonGivesTheWallClock) {
  constexpr double kSpeed = 2;
  const SessionCopy session;
  EXPECT_FALSE(read_session_dir(session.path()).wall.has_value());
  session.write("session.json", R"({"session_id":"s-1","started_at":{"t_ms":0,)"
                                R"("wall":"2026-11-28T11:27:00.250Z"},"speed":2,)"
                                R"("video":"/v.mp4","audio_kind":"from_video","audio":null,)"
                                R"("audio_offset_ms":0})");
  const SessionDir read = read_session_dir(session.path());
  ASSERT_TRUE(read.wall.has_value());
  const proto::WallClock wall = read.wall.value_or(proto::WallClock{});
  EXPECT_EQ(proto::format_wall(wall.start), "2026-11-28T11:27:00.250Z");
  EXPECT_DOUBLE_EQ(wall.speed, kSpeed);
}

TEST(SessionDirTest, SessionJsonWithASessionTimeIsMalformed) {
  const SessionCopy session;
  session.write("session.json", R"({"started_at":{"t_ms":0,"wall":"s:0"},"speed":1})");
  EXPECT_NE(read_error(session.path()).find("session.json"), std::string::npos);
}

constexpr const char* kIntents =
    R"({"event":"intent","intent_id":2,"text":"배터리는 80%","t_start_ms":5000,"t_end_ms":null,)"
    R"("hint":"auto"})"
    "\n"
    R"({"event":"intent","intent_id":1,"text":"도착까지 5분","t_start_ms":500,"t_end_ms":null,)"
    R"("hint":"auto"})"
    "\n"
    R"({"event":"intent","intent_id":1,"text":"도착까지 5분","t_start_ms":500,"t_end_ms":2500,)"
    R"("hint":"none"})"
    "\n";

TEST(SessionDirTest, IntentsKeepTheLastLinePerIdInIdOrder) {
  const SessionCopy session;
  EXPECT_TRUE(read_session_dir(session.path()).intents.empty());
  session.write("intents.jsonl", kIntents);
  const std::vector<TimedIntent> intents = read_session_dir(session.path()).intents;
  ASSERT_EQ(intents.size(), 2U);
  EXPECT_EQ(intents.at(0).intent_id, 1);
  EXPECT_EQ(intents.at(0).text, "도착까지 5분");
  EXPECT_EQ(intents.at(0).t_start_ms, 500);
  EXPECT_EQ(intents.at(0).t_end_ms, 2500);
  EXPECT_EQ(intents.at(0).hint, Hint::kNone);
  EXPECT_EQ(intents.at(1).intent_id, 2);
  EXPECT_EQ(intents.at(1).t_end_ms, std::nullopt);
  EXPECT_EQ(intents.at(1).hint, Hint::kAuto);
}

TEST(SessionDirTest, UnknownHintIsNamedByFileAndLine) {
  const SessionCopy session;
  session.write("intents.jsonl", R"({"event":"intent","intent_id":1,"text":"a","t_start_ms":0,)"
                                 R"("t_end_ms":null,"hint":"later"})"
                                 "\n");
  EXPECT_NE(read_error(session.path()).find("intents.jsonl:1:"), std::string::npos);
}

// The units of the report: the agent's intents, else the script, else what was heard.
TEST(SessionDirTest, AnalyzesIntentsThenScriptThenHeardSentences) {
  const SessionCopy session;
  const Report scripted = analyze_session(read_session_dir(session.path()), kThresholds);
  ASSERT_EQ(scripted.checks.size(), 2U);
  ASSERT_TRUE(scripted.checks.at(0).speech.has_value());
  const SpeechCheck line = scripted.checks.at(0).speech.value_or(SpeechCheck{});
  EXPECT_TRUE(std::holds_alternative<ScriptLine>(line.unit));

  session.write("intents.jsonl", kIntents);
  const Report intended = analyze_session(read_session_dir(session.path()), kThresholds);
  ASSERT_EQ(intended.checks.size(), 2U);
  ASSERT_TRUE(intended.checks.at(0).speech.has_value());
  const SpeechCheck intent = intended.checks.at(0).speech.value_or(SpeechCheck{});
  EXPECT_EQ(std::get<IntentTiming>(intent.unit).intent_id, 1);
  EXPECT_EQ(std::get<NotComparable>(intended.checks.at(0).screen), NotComparable::kIntroHint);

  fs::remove(session.path() / "intents.jsonl");
  fs::remove(session.path() / "script.txt");
  const Report heard = analyze_session(read_session_dir(session.path()), kThresholds);
  ASSERT_EQ(heard.checks.size(), 1U);
  EXPECT_FALSE(heard.checks.at(0).speech.has_value());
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

// A value out of range made a report that looked valid: T_conf 0 divides by zero, a negative
// window inverts it, and a fraction above 1 can never pass.
TEST(ThresholdsTest, RejectsAValueOutOfRange) {
  EXPECT_THROW(thresholds_from(R"({"sync": 1.5})"), std::runtime_error);
  EXPECT_THROW(thresholds_from(R"({"term_match": -0.1})"), std::runtime_error);
  EXPECT_THROW(thresholds_from(R"({"ocr_confidence": 0})"), std::runtime_error);
  EXPECT_THROW(thresholds_from(R"({"window_ms": -1})"), std::runtime_error);
  EXPECT_THROW(thresholds_from(R"({"dtw_report_ms": 600001})"), std::runtime_error);
  EXPECT_THROW(thresholds_from(R"({"dtw_lambda_per_s": -0.01})"), std::runtime_error);
  EXPECT_NO_THROW(thresholds_from(R"({"sync": 0, "coverage": 1, "window_ms": 0})"));
  EXPECT_NO_THROW(thresholds_from(R"({"ocr_confidence": 1, "dtw_report_ms": 600000})"));
}

}  // namespace
}  // namespace democue::compare
