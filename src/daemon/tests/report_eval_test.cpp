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

std::string scene(const std::string& shot, std::int64_t start, std::int64_t end,
                  const std::string& kinds_json) {
  return R"({"shot":")" + shot + R"(","t_start_ms":)" + std::to_string(start) + R"(,"t_end_ms":)" +
         std::to_string(end) + R"(,"expected_findings":)" + kinds_json + "}";
}

std::string finding_label(const std::string& kind) {
  return R"({"kind":")" + kind + R"(","label":"a","expected":{},"observed":{}})";
}

RunLabels labels(const std::string& units, const std::string& scenes = "") {
  return parse_run_labels(R"({"variant":"e1_car_p3","set":"E1","app":"car","split":"tune",)"
                          R"("input":{},"units":[)" +
                          units + R"(],"scenes":[)" + scenes + "]}");
}

std::string check(std::int64_t t, const std::string& type, const std::string& cause,
                  const std::string& speech = "null") {
  return R"({"t":{"t_ms":)" + std::to_string(t) + R"(,"wall":null},"type":")" + type +
         R"(","cause":")" + cause + R"(","evidence":{"speech":)" + speech + "}}";
}

std::string finding(std::int64_t t, const std::string& kind) {
  return R"({"t":{"t_ms":)" + std::to_string(t) +
         R"(,"wall":null},"type":"internal_consistency","cause":"content","evidence":{"kind":")" +
         kind + R"("}})";
}

Report report(const std::string& items) {
  return parse_report(R"({"session_id":"s","partial":false,"summary":{"duration_ms":60000},)"
                      R"("items":[)" +
                      items + "]}");
}

// One problem line at [10 s, 12 s] and one content_sync problem item at `t`.
RunScore one_item_at(std::int64_t t) {
  constexpr std::int64_t kStartMs = 10000;
  constexpr std::int64_t kEndMs = 12000;
  return score_run(labels(unit(kStartMs, kEndMs, "content_sync")),
                   report(check(t, "content_sync", "screen_timing")));
}

// design.md 10.2: the report time must lie within ±1 s of the labeled line.
TEST(ScoreRunTest, ItemWithinOneSecondOfTheLineDetectsIt) {
  EXPECT_EQ(one_item_at(9000).detected, 1U);
  EXPECT_EQ(one_item_at(13000).detected, 1U);
  EXPECT_EQ(one_item_at(13000).items_true, 1U);
}

TEST(ScoreRunTest, ItemOutsideOneSecondMissesTheLine) {
  EXPECT_EQ(one_item_at(8999).detected, 0U);
  EXPECT_EQ(one_item_at(13001).detected, 0U);
  EXPECT_EQ(one_item_at(13001).items_true, 0U);
  EXPECT_EQ(one_item_at(13001).problem_items, 1U);
}

TEST(ScoreRunTest, EachItemMatchesOnlyTheNearestLine) {
  const RunLabels l =
      labels(unit(0, 2000, "content_sync") + "," + unit(2500, 4500, "content_sync"));
  const RunScore one = score_run(l, report(check(2300, "content_sync", "screen_timing")));
  EXPECT_EQ(one.problem_units, 2U);
  EXPECT_EQ(one.detected, 1U);
  EXPECT_EQ(one.items_true, 1U);

  const RunScore two = score_run(l, report(check(1000, "content_sync", "screen_timing") + "," +
                                           check(2300, "content_sync", "screen_timing")));
  EXPECT_EQ(two.detected, 2U);
}

// An item on a correct neighbor line is a false positive there, not a hit on the problem line.
TEST(ScoreRunTest, ItemNearestACorrectLineFlagsThatLine) {
  const RunLabels l = labels(unit(0, 2000, "content_sync") + "," + unit(2500, 4500, "none"));
  const RunScore s = score_run(l, report(check(2600, "content_sync", "screen_timing")));
  EXPECT_EQ(s.detected, 0U);
  EXPECT_EQ(s.items_true, 0U);
  EXPECT_EQ(s.none_flagged, 1U);
}

TEST(ScoreRunTest, ExcludedAndUndetectableLinesStayOutOfRecall) {
  const RunLabels l = labels(
      unit(0, 2000, "content_sync") + "," +
      unit(5000, 7000, "content_sync", R"("expected_cause":["screen_timing"],"detectable":false)") +
      "," + unit(10000, 12000, "excluded", R"("expected_cause":[])"));
  const RunScore s = score_run(l, report(check(1000, "content_sync", "screen_timing") + "," +
                                         check(6000, "content_sync", "screen_timing") + "," +
                                         check(11000, "content_sync", "screen_timing")));
  EXPECT_EQ(s.problem_units, 1U);
  EXPECT_EQ(s.detected, 1U);
  EXPECT_EQ(s.undetectable, 1U);
  EXPECT_EQ(s.undetectable_detected, 1U);
  EXPECT_EQ(s.excluded, 1U);
  EXPECT_EQ(s.problem_items, 3U);
  EXPECT_EQ(s.items_ignored, 1U);
  EXPECT_EQ(s.items_true, 2U);
}

TEST(ScoreRunTest, OtherTypeIsAConfusionNotADetection) {
  const RunLabels l = labels(unit(0, 2000, "speech_fidelity", R"("expected_cause":["tts"])"));
  const RunScore s = score_run(l, report(check(1000, "content_sync", "screen_timing")));
  EXPECT_EQ(s.detected, 0U);
  EXPECT_EQ(s.confused, 1U);
  EXPECT_EQ(s.items_true, 0U);
}

TEST(ScoreRunTest, CauseIsRightWhenItIsAnyExpectedCause) {
  const RunLabels l = labels(unit(0, 2000, "content_sync") + "," +
                             unit(5000, 7000, "content_sync", R"("expected_cause":["tts"])"));
  const RunScore s = score_run(l, report(check(1000, "content_sync", "screen_timing") + "," +
                                         check(6000, "content_sync", "screen_timing")));
  EXPECT_EQ(s.detected, 2U);
  EXPECT_EQ(s.cause_ok, 1U);
}

TEST(ScoreRunTest, CorrectLinesWithAProblemItemAreFalsePositives) {
  const RunLabels l = labels(unit(0, 2000, "none", R"("expected_cause":[])") + "," +
                             unit(5000, 7000, "none", R"("expected_cause":[])") + "," +
                             unit(10000, 12000, "none", R"("expected_cause":[])"));
  const Report r =
      report(check(500, "content_sync", "screen_timing") + "," +
             check(1500, "speech_fidelity", "tts") + "," + check(6000, "content_sync", "none"));
  const RunScore s = score_run(l, r);
  EXPECT_EQ(s.none_units, 3U);
  EXPECT_EQ(s.none_flagged, 1U);
  EXPECT_EQ(s.problem_items, 2U);
  EXPECT_EQ(r.ok_checks, 1U);
}

// word_diffs (design.md 8.5) leaves the side of a word that does not exist null.
TEST(ScoreRunTest, ScoresWordDiffsOfTheMatchedItem) {
  const RunLabels l = labels(unit(
      0, 2000, "speech_fidelity",
      R"("expected_cause":["tts"],"expected_diffs":["substituted:속도와>연비와","missing:오늘"])"));
  const std::string speech =
      R"({"coverage":1,"wer":0.2,"fidelity_ok":false,"word_diffs":[)"
      R"({"op":"substituted","intended":"속도와","heard":"연비와","t_ms":500},)"
      R"({"op":"missing","intended":"오늘","heard":null,"t_ms":700},)"
      R"({"op":"inserted","intended":null,"heard":"예쁜","t_ms":900}]})";
  const RunScore s = score_run(l, report(check(1000, "speech_fidelity", "tts", speech)));
  EXPECT_EQ(s.detected, 1U);
  EXPECT_EQ(s.diffs.true_pos, 2U);
  EXPECT_EQ(s.diffs.false_pos, 1U);
  EXPECT_EQ(s.diffs.false_neg, 0U);
}

// Scenes overlap by the crossfade; a finding there belongs to the scene that just started.
TEST(ScoreRunTest, FindingsMatchExpectedFindingsOfTheirKindOnce) {
  const std::string scenes =
      scene("01", 0, 4000, "[" + finding_label("count_mismatch") + "]") + "," +
      scene("02", 3500, 7500, "[]") + "," +
      scene("03", 7000, 11000,
            "[" + finding_label("value_mismatch") + "," + finding_label("count_mismatch") + "]") +
      "," + scene("04", 10500, 14500, "[" + finding_label("exclusive_states") + "]");
  const RunLabels l = labels("", scenes);
  const RunScore s = score_run(
      l, report(finding(0, "count_mismatch") + "," + finding(3600, "count_mismatch") + "," +
                finding(7000, "value_mismatch") + "," + finding(7100, "count_mismatch") + "," +
                finding(8000, "count_mismatch") + "," + finding(20000, "exclusive_states")));
  EXPECT_EQ(s.consistency.at("count_mismatch").true_pos, 2U);
  EXPECT_EQ(s.consistency.at("count_mismatch").false_pos, 2U);
  EXPECT_EQ(s.consistency.at("count_mismatch").false_neg, 0U);
  EXPECT_EQ(s.consistency.at("value_mismatch").true_pos, 1U);
  EXPECT_EQ(s.consistency.at("exclusive_states").false_pos, 1U);
  EXPECT_EQ(s.consistency.at("exclusive_states").false_neg, 1U);
  ASSERT_EQ(s.unmatched.size(), 3U);
  EXPECT_EQ(s.unmatched.at(0).shot, "02");
  EXPECT_EQ(s.unmatched.at(0).variant, "e1_car_p3");
  EXPECT_EQ(s.unmatched.at(1).shot, "03");
  EXPECT_EQ(s.unmatched.at(2).shot, "");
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

TEST(ParseTest, OffScreenItemIsNotAProblem) {
  const Report r = report(check(500, "content_sync", "off_screen"));
  EXPECT_EQ(r.ok_checks, 1U);
  EXPECT_TRUE(r.problems.empty());
}

TEST(ParseTest, PictureSentenceSetIsKnown) {
  EXPECT_EQ(parse_run_labels(R"({"variant":"e5_car","set":"E5","split":"tune","units":[],)"
                             R"("scenes":[]})")
                .set,
            "E5");
}

TEST(ParseTest, MalformedFilesThrow) {
  EXPECT_ANY_THROW(parse_run_labels("{"));
  EXPECT_ANY_THROW(parse_run_labels(R"({"variant":"v","set":"E9","split":"tune","units":[],)"
                                    R"("scenes":[]})"));
  EXPECT_ANY_THROW(labels(unit(0, 1, "late")));
  EXPECT_ANY_THROW(parse_report(R"({"summary":{"duration_ms":1}})"));
  EXPECT_ANY_THROW(report(check(0, "content_sync", "bored")));
}

}  // namespace
}  // namespace democue::dev
