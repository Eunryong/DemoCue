#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <ios>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "cli_run.h"
#include "democue/protocol/runtime.h"
#include "democue/protocol/time.h"
#include "democue_test/cli.h"

namespace {

namespace fs = std::filesystem;
namespace proto = democue::proto;
using democue::test::CliTest;
using democue::test::error_code;
using democue::test::Printed;
using nlohmann::json;

// Scene 0 shows two states that cannot both hold (internal_consistency) and none of the words
// heard over it (content_sync); scene 1 lost its OCR (pipeline_gap); the log dropped scene 9's
// start; "네 좋습니다" has nothing to look for on screen (an ok check); scene 2 is on screen
// while "충분합니다" is heard as "부족합니다" (speech_fidelity).
constexpr const char* kScenes =
    R"({"event":"scene_start","scene_id":0,"t_ms":0,"transition":"start"})"
    "\n"
    R"({"event":"scene_stable","scene_id":0,"t_ms":300,"keyframe":{"t_ms":100,"sharpness":9}})"
    "\n"
    R"({"event":"scene_ocr","scene_id":0,"ocr_status":"ready","t_ms":400,"image":[1280,720],)"
    R"("blocks":[{"text":"• 도착","confidence":0.95,"box":[[459,186],[518,186],[518,210],[459,210]]},)"
    R"({"text":"• 주행 중","confidence":0.95,"box":[[558,185],[635,185],[635,211],[558,211]]},)"
    R"({"text":"서울숲 도착","confidence":0.95,"box":[[447,245],[713,245],[713,299],[447,299]]}]})"
    "\n"
    R"({"event":"scene_start","scene_id":1,"t_ms":6000,"transition":"cut"})"
    "\n"
    R"({"event":"scene_ocr","scene_id":1,"ocr_status":"dropped","reason":"queue_full"})"
    "\n"
    R"({"event":"scene_ocr","scene_id":9,"ocr_status":"dropped","reason":"queue_full"})"
    "\n"
    R"({"event":"scene_start","scene_id":2,"t_ms":12000,"transition":"cut"})"
    "\n"
    R"({"event":"scene_ocr","scene_id":2,"ocr_status":"ready","t_ms":12400,"image":[1280,720],)"
    R"("blocks":[{"text":"배터리 상태","confidence":0.95,"box":[[20,20],[220,20],[220,50],[20,50]]}]})"
    "\n";

// Words carry the morphemes Kiwi finds in them (democue_test/kiwi_morphs.h).
constexpr const char* kUtterances =
    R"({"event":"utterance","utterance_id":0,"status":"final","t_start_ms":1000,"t_end_ms":3000,)"
    R"("text":"점수 기록은 남기지 않습니다","words":[)"
    R"({"text":"점수","t_start_ms":1000,"t_end_ms":1400,"prob":0.9,)"
    R"("morphs":[["점수","NNG",0,2]]},)"
    R"({"text":"기록은","t_start_ms":1500,"t_end_ms":1900,"prob":0.9,)"
    R"("morphs":[["기록","NNG",0,2],["은","JX",2,3]]},)"
    R"({"text":"남기지","t_start_ms":2000,"t_end_ms":2400,"prob":0.9,)"
    R"("morphs":[["남기","VV",0,2],["지","EC",2,3]]},)"
    R"({"text":"않습니다","t_start_ms":2500,"t_end_ms":3000,"prob":0.9,)"
    R"("morphs":[["않","VX",0,1],["습니다","EF",1,4]]}],)"
    R"("avg_prob":0.9,"degraded":false})"
    "\n"
    R"({"event":"utterance","utterance_id":2,"status":"final","t_start_ms":8000,"t_end_ms":9000,)"
    R"("text":"네 좋습니다","words":[{"text":"네","t_start_ms":8000,"t_end_ms":8300,"prob":0.9},)"
    R"({"text":"좋습니다","t_start_ms":8400,"t_end_ms":9000,"prob":0.9}],)"
    R"("avg_prob":0.9,"degraded":false})"
    "\n"
    R"({"event":"utterance","utterance_id":1,"status":"final","t_start_ms":13000,)"
    R"("t_end_ms":14200,"text":"배터리는 부족합니다","words":[)"
    R"({"text":"배터리는","t_start_ms":13000,"t_end_ms":13500,"prob":0.9,)"
    R"("morphs":[["배터리","NNG",0,3],["는","JX",3,4]]},)"
    R"({"text":"부족합니다","t_start_ms":13600,"t_end_ms":14200,"prob":0.9,)"
    R"("morphs":[["부족","NNG",0,2],["하","XSA",2,3],["ᆸ니다","EF",2,5]]}],)"
    R"("avg_prob":0.9,"degraded":false})"
    "\n";

constexpr const char* kSummary =
    R"({"duration_ms":15000,"media_end_ms":15000,"counts":{"frames_dropped":0,)"
    R"("ocr_dropped_queue_full":1,"ocr_dropped_superseded":0,"log_dropped":1,)"
    R"("audio_dropped_samples":0,"asr_audio_skipped_ms":40}})";

void write(const fs::path& file, const std::string& text) { std::ofstream(file) << text; }

// A hand-built session log directory under <base>/sessions, named in that log root's session list.
fs::path logged_session(const fs::path& base, const std::string& id) {
  const fs::path dir = base / "sessions" / id;
  fs::create_directories(dir);
  write(dir / "scenes.jsonl", kScenes);
  write(dir / "utterances.jsonl", kUtterances);
  write(dir / "script.txt", "점수 기록은 남기지 않습니다\n네 좋습니다\n배터리는 충분합니다\n");
  write(dir / "summary.json", kSummary);
  const proto::SessionRecord record{
      .session_id = id,
      .log_dir = dir,
      .pid = 1,
      .started = proto::WallTime{},
  };
  EXPECT_EQ(proto::append_session(base / "sessions" / proto::kSessionsFile, record), std::nullopt);
  return dir;
}

std::vector<std::string> item_types(const Printed& r) {
  std::vector<std::string> types;
  for (const json& item : r.envelope.at("data").at("items")) {
    types.push_back(item.at("type"));
  }
  return types;
}

class ReportTest : public CliTest {
 protected:
  [[nodiscard]] Printed report(std::vector<std::string> args = {}) const {
    args.insert(args.begin(), {"report", "--out", (base() / "sessions").string()});
    return democue(args);
  }
};

TEST_F(ReportTest, NoSessionRecordIsSessionNotStarted) {
  const Printed r = report();
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "SESSION_NOT_STARTED");
  EXPECT_EQ(r.envelope.at("error").at("message"), "no session record");
  logged_session(base(), "s-1");
  EXPECT_EQ(error_code(report({"--session", "s-9"})), "SESSION_NOT_STARTED");
}

// A finished session, read with no daemon running: every item type, in time order.
TEST_F(ReportTest, FinishedSessionReportsEveryItemTypeWithoutADaemon) {
  logged_session(base(), "s-1");
  const Printed r = report();
  EXPECT_EQ(r.exit_code, 0);
  EXPECT_EQ(r.envelope.at("meta").at("session_id"), "s-1");
  EXPECT_TRUE(r.envelope.at("meta").at("now_ms").is_null());
  const json& data = r.envelope.at("data");
  EXPECT_EQ(data.at("session_id"), "s-1");
  EXPECT_EQ(data.at("partial"), false);
  EXPECT_EQ(item_types(r), (std::vector<std::string>{"internal_consistency", "content_sync",
                                                     "pipeline_gap", "speech_fidelity"}));
  EXPECT_EQ(data.at("items").at(2).at("evidence").at("scene_id"), 1);
  EXPECT_TRUE(data.at("items").at(0).at("t").at("wall").is_null());  // no session.json
  const json& coverage = data.at("summary").at("coverage");
  EXPECT_EQ(coverage.at("asr_gap_ms"), 40);
  EXPECT_EQ(coverage.at("ocr_skipped_scenes"), 1);
  EXPECT_TRUE(data.at("next_cursor").is_null());
}

// While the daemon writes the log: no summary.json, and a line it has not finished.
TEST_F(ReportTest, LiveSessionIsPartial) {
  const fs::path dir = logged_session(base(), "s-1");
  fs::remove(dir / "summary.json");
  std::ofstream(dir / "utterances.jsonl", std::ios::app) << R"({"event":"utterance","utter)";
  const Printed r = report();
  EXPECT_EQ(r.exit_code, 0);
  const json& data = r.envelope.at("data");
  EXPECT_EQ(data.at("partial"), true);
  EXPECT_TRUE(data.at("summary").at("coverage").at("asr_gap_ms").is_null());
  EXPECT_EQ(data.at("summary").at("duration_ms"), 14200);  // the last heard word
  EXPECT_EQ(item_types(r).size(), 4U);
}

TEST_F(ReportTest, SessionJsonGivesEveryTimeItsWallTime) {
  const fs::path dir = logged_session(base(), "s-1");
  write(dir / "session.json",
        R"({"session_id":"s-1","started_at":{"t_ms":0,"wall":"2026-11-28T11:27:00.000Z"},)"
        R"("speed":1,"video":"/v.mp4","audio_kind":"from_video","audio":null,)"
        R"("audio_offset_ms":0})");
  const Printed r = report({"--types", "speech_fidelity"});
  const json& item = r.envelope.at("data").at("items").at(0);
  EXPECT_EQ(item.at("t").at("wall"), "2026-11-28T11:27:13.000Z");
  EXPECT_EQ(item.at("evidence").at("speech").at("actual_end").at("wall"),
            "2026-11-28T11:27:14.200Z");
}

// The agent's checked intents replace the script as the report's units.
TEST_F(ReportTest, IntentsAreTheUnitsWhenTheAgentCheckedAny) {
  const fs::path dir = logged_session(base(), "s-1");
  write(dir / "intents.jsonl",
        R"({"event":"intent","intent_id":1,"text":"점수 기록은 남기지 않습니다",)"
        R"("t_start_ms":900,"t_end_ms":null,"hint":"auto"})"
        "\n"
        R"({"event":"intent","intent_id":1,"text":"점수 기록은 남기지 않습니다",)"
        R"("t_start_ms":900,"t_end_ms":3100,"hint":"auto"})"
        "\n");
  const Printed r = report({"--types", "content_sync", "--include-ok"});
  const json& items = r.envelope.at("data").at("items");
  ASSERT_EQ(items.size(), 1U);
  EXPECT_EQ(items.at(0).at("intended_text"), "점수 기록은 남기지 않습니다");
  EXPECT_EQ(items.at(0).at("evidence").at("speech").at("delay_ms"), 100);
  EXPECT_EQ(r.envelope.at("data").at("summary").at("checks_total"), 1);
}

TEST_F(ReportTest, FiltersByTypeSeverityAndOk) {
  logged_session(base(), "s-1");
  EXPECT_EQ(item_types(report({"--types", "pipeline_gap,internal_consistency"})),
            (std::vector<std::string>{"internal_consistency", "pipeline_gap"}));
  for (const json& item : report({"--min-severity", "0.99"}).envelope.at("data").at("items")) {
    EXPECT_GE(item.at("severity_score").get<double>(), 0.99);
  }
  EXPECT_EQ(item_types(report({"--types", "content_sync"})),
            std::vector<std::string>{"content_sync"});
  const Printed with_ok = report({"--types", "content_sync", "--include-ok"});
  EXPECT_EQ(item_types(with_ok), (std::vector<std::string>{"content_sync", "content_sync"}));
  EXPECT_EQ(with_ok.envelope.at("data").at("items").at(1).at("cause"), "none");
}

TEST_F(ReportTest, PagesWithLimitAndCursor) {
  logged_session(base(), "s-1");
  std::vector<std::string> seen;
  std::optional<std::string> cursor;
  for (int page = 0; page < 4; ++page) {
    std::vector<std::string> args{"--limit", "1"};
    if (cursor) {
      args.insert(args.end(), {"--cursor", *cursor});
    }
    const Printed r = report(args);
    ASSERT_EQ(item_types(r).size(), 1U);
    seen.push_back(item_types(r).at(0));
    const json& next = r.envelope.at("data").at("next_cursor");
    cursor = next.is_null() ? std::nullopt : std::optional(next.get<std::string>());
  }
  EXPECT_FALSE(cursor.has_value());
  EXPECT_EQ(seen, item_types(report()));
}

TEST_F(ReportTest, CursorNoReportGaveExitsTwo) {
  logged_session(base(), "s-1");
  const Printed r = report({"--cursor", "page-2"});
  EXPECT_EQ(r.exit_code, 2);
  EXPECT_EQ(error_code(r), "INVALID_ARGUMENT");
  EXPECT_EQ(r.envelope.at("error").at("details").at("flag"), "--cursor");
}

TEST_F(ReportTest, SessionOptionPicksAnEarlierSession) {
  logged_session(base(), "s-1");
  const fs::path later = logged_session(base(), "s-2");
  fs::remove(later / "summary.json");
  EXPECT_EQ(report().envelope.at("data").at("partial"), true);
  const Printed earlier = report({"--session", "s-1"});
  EXPECT_EQ(earlier.envelope.at("meta").at("session_id"), "s-1");
  EXPECT_EQ(earlier.envelope.at("data").at("partial"), false);
}

TEST_F(ReportTest, UnreadableLogDirectoryIsAnEngineErrorNamingIt) {
  const fs::path dir = logged_session(base(), "s-1");
  fs::remove(dir / "scenes.jsonl");
  const Printed r = report();
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "ENGINE_ERROR");
  EXPECT_EQ(r.envelope.at("error").at("details").at("path"), dir.string());
  EXPECT_EQ(r.envelope.at("meta").at("session_id"), "s-1");
}

}  // namespace
