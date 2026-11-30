#include <gtest/gtest.h>

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/wire.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/time.h"
#include "democue/shared/report_names.h"
#include "democue_test/schema.h"
#include "report_fixture.h"

namespace democue::compare {
namespace {

using nlohmann::json;
using report_fixture::data;
using report_fixture::every_item;
using report_fixture::report;
using report_fixture::session;
using report_fixture::written;

// Scene 4 lost its OCR: the report says that stretch was not checked (6.8).
TEST(ReportReplyTest, DroppedOcrSceneIsAPipelineGap) {
  const json item = written(false).at("items").at(2);
  EXPECT_EQ(item.at("t").at("t_ms"), 5000);
  EXPECT_EQ(item.at("type"), "pipeline_gap");
  EXPECT_EQ(item.at("cause"), "unknown");
  EXPECT_DOUBLE_EQ(item.at("severity_score").get<double>(), 1);
  EXPECT_EQ(item.at("scene_id"), 4);
  EXPECT_EQ(item.at("screen_top_text"), json::array());
  EXPECT_EQ(item.at("evidence"), json::parse(R"({"gap":"ocr_dropped","scene_id":4,
      "t_start_ms":5000,"t_end_ms":9000})"));
}

json filtered(const std::vector<ItemType>& types, double min_severity, bool include_ok) {
  proto::ReportArgs args = every_item(include_ok);
  args.query.types = types;
  args.query.min_severity = min_severity;
  return data(session(), report(), args);
}

std::vector<std::string> types_of(const json& out) {
  std::vector<std::string> types;
  for (const json& item : out.at("items")) {
    types.push_back(item.at("type"));
  }
  return types;
}

TEST(ReportReplyTest, FiltersByTypeAndSeverityButSummarizesEverything) {
  constexpr double kSevere = 0.6;
  const json speech = filtered({ItemType::kSpeechFidelity}, 0, false);
  EXPECT_EQ(types_of(speech), std::vector<std::string>{"speech_fidelity"});
  EXPECT_EQ(speech.at("summary"), written(false).at("summary"));
  // Severities: finding 1, content 0.75, gap 1, speech 0.5.
  EXPECT_EQ(types_of(filtered({}, kSevere, false)),
            (std::vector<std::string>{"internal_consistency", "content_sync", "pipeline_gap"}));
  EXPECT_EQ(types_of(filtered({ItemType::kPipelineGap, ItemType::kContentSync}, 0, true)),
            (std::vector<std::string>{"content_sync", "pipeline_gap", "content_sync"}));
}

TEST(ReportReplyTest, PagesWithTheCursorUntilTheEnd) {
  proto::ReportArgs args = every_item(true);
  args.query.limit = 2;
  const json first = data(session(), report(), args);
  EXPECT_EQ(types_of(first), (std::vector<std::string>{"internal_consistency", "content_sync"}));
  EXPECT_EQ(first.at("next_cursor"), "o:2");
  args.cursor = first.at("next_cursor").get<std::string>();
  const json second = data(session(), report(), args);
  EXPECT_EQ(types_of(second), (std::vector<std::string>{"pipeline_gap", "speech_fidelity"}));
  args.cursor = second.at("next_cursor").get<std::string>();
  const json last = data(session(), report(), args);
  EXPECT_EQ(types_of(last), std::vector<std::string>{"content_sync"});
  EXPECT_TRUE(last.at("next_cursor").is_null());
  args.cursor = "o:9";
  EXPECT_EQ(data(session(), report(), args).at("items"), json::array());
}

TEST(ReportReplyTest, CursorNoReportGaveIsAnArgumentError) {
  for (const char* cursor : {"x", "o:", "o:-1", "o:2x", "2"}) {
    proto::ReportArgs args = every_item(false);
    args.cursor = cursor;
    const proto::Reply reply = report_reply(session(), report(), kThresholds, args);
    ASSERT_TRUE(std::holds_alternative<proto::Error>(reply)) << cursor;
    const auto& error = std::get<proto::Error>(reply);
    EXPECT_EQ(error.code, proto::ErrorCode::kInvalidArgument) << cursor;
    EXPECT_EQ(error.details.at("flag"), "--cursor");
  }
}

// While the session runs there is no summary.json: the report is partial and leaves out what only
// the summary knows.
TEST(ReportReplyTest, LiveSessionIsPartialWithoutProcessingOrAsrGap) {
  constexpr std::uint64_t kSkipped = 2;
  SessionDir live = session();
  live.summary.reset();
  live.ocr_skipped_scenes = kSkipped;
  const json out = data(live, report());
  EXPECT_EQ(out.at("partial"), true);
  EXPECT_FALSE(out.contains("processing"));
  EXPECT_FALSE(out.contains("input"));
  EXPECT_TRUE(out.at("summary").at("coverage").at("asr_gap_ms").is_null());
  EXPECT_EQ(out.at("summary").at("coverage").at("ocr_skipped_scenes"), kSkipped);
}

// schemas/report.json is strict (every field required, no others), so a field a report can emit
// that the schema lacks fails here. Between them these reports hold every item type, an ok check,
// a heard sentence, an unheard line, an intent, a wall clock and a partial session.
TEST(ReportReplyTest, EveryReportShapeMatchesTheSchema) {
  constexpr std::int64_t kEarlyMs = -200;
  constexpr std::int64_t kSharedMs = 80;
  const auto schema = test::load_schema("report.json");
  SessionDir live = session();
  live.summary.reset();
  live.wall = proto::WallClock{};
  Report unheard = report();
  unheard.checks.at(0).heard.reset();
  SpeechCheck line = unheard.checks.at(0).speech.value_or(SpeechCheck{});
  line.unit = IntentTiming{.intent_id = 1, .delay_ms = std::nullopt, .overlap = std::nullopt};
  unheard.checks.at(0).speech = line;
  unheard.checks.at(0).screen = NotComparable::kIntroHint;
  SpeechCheck overlapping = unheard.checks.at(1).speech.value_or(SpeechCheck{});
  overlapping.unit = IntentTiming{
      .intent_id = 2,
      .delay_ms = kEarlyMs,
      .overlap = Overlap{.with_utterance_id = 0, .overlap_ms = kSharedMs},
  };
  unheard.checks.at(1).speech = overlapping;
  proto::ReportArgs paged = every_item(true);
  paged.query.limit = 1;
  const std::vector<json> outputs{
      written(false),
      written(true),
      data(live, report()),
      data(session(), unheard),
      data(live, unheard, paged),
  };
  for (const json& out : outputs) {
    EXPECT_TRUE(test::matches_schema(schema, out));
  }
  std::set<std::string> types;
  for (const json& out : outputs) {
    for (const json& item : out.at("items")) {
      types.insert(item.at("type").get<std::string>());
    }
  }
  EXPECT_EQ(types.size(), 4U);
}

}  // namespace
}  // namespace democue::compare
