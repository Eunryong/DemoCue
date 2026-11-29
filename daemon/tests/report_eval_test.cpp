#include "report_eval.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace democue::dev {
namespace {

std::string unit(std::int64_t start, std::int64_t end, const std::string& type,
                 const std::string& extra = R"("expected_cause":["screen_timing","tts"])") {
  return R"({"line":0,"text":"","heard_text":"","t_start_ms":)" + std::to_string(start) +
         R"(,"t_end_ms":)" + std::to_string(end) + R"(,"expected_type":")" + type + R"(",)" +
         extra + "}";
}

RunLabels labels(const std::string& units, const std::string& scenes = "") {
  return parse_run_labels(R"({"variant":"e1_car_p3","set":"E1","app":"car","split":"tune",)"
                          R"("input":{},"units":[)" +
                          units + R"(],"scenes":[)" + scenes + "]}");
}

std::string check(std::int64_t t, const std::string& type, const std::string& cause,
                  const std::string& speech = "null") {
  return R"({"t":{"t_ms":)" + std::to_string(t) + R"(,"wall":null},"type":")" + type +
         R"(","cause":")" + cause + R"(","evidence":{"line":0,"speech":)" + speech + "}}";
}

Report report(const std::string& items) {
  return parse_report(R"({"session_id":"s","partial":false,"summary":{"duration_ms":60000},)"
                      R"("items":[)" +
                      items + "]}");
}

TEST(ParseTest, ReadsLinesAndProblemItems) {
  const RunLabels l = labels(
      unit(0, 2000, "speech_fidelity",
           R"("expected_cause":["tts"],"expected_diffs":["substituted:12킬로미터예요>21km예요"])") +
      "," + unit(3000, 4000, "content_sync", R"("expected_cause":["tts"],"detectable":false)"));
  ASSERT_EQ(l.units.size(), 2U);
  EXPECT_EQ(l.units.at(0).expected, LineType::speech_fidelity);
  EXPECT_TRUE(l.units.at(0).detectable);
  EXPECT_EQ(l.units.at(0).diffs,
            std::vector<std::string>{"substituted:12킬로미터예요>21킬로미터예요"});
  EXPECT_FALSE(l.units.at(1).detectable);

  const Report r =
      report(check(500, "content_sync", "none") + "," + check(1000, "speech_fidelity", "tts") +
             "," + R"({"t":{"t_ms":0,"wall":null},"type":"pipeline_gap","cause":"unknown"})");
  EXPECT_EQ(r.items, 3U);
  EXPECT_EQ(r.ok_checks, 1U);
  ASSERT_EQ(r.problems.size(), 1U);
  EXPECT_EQ(r.problems.at(0).type, LineType::speech_fidelity);
  EXPECT_EQ(r.duration_ms, 60000);
  EXPECT_FALSE(r.dropped_total.has_value());
}

TEST(ParseTest, MalformedFilesThrow) {
  EXPECT_ANY_THROW(parse_run_labels("{"));
  EXPECT_ANY_THROW(labels(unit(0, 1, "late")));
  EXPECT_ANY_THROW(parse_report(R"({"summary":{"duration_ms":1}})"));
  EXPECT_ANY_THROW(report(check(0, "content_sync", "bored")));
}

}  // namespace
}  // namespace democue::dev
