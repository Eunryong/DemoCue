#include <gtest/gtest.h>

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>

#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/snapshot.h"
#include "democue/protocol/time.h"
#include "democue/speech.h"

namespace democue::compare {
namespace {

using nlohmann::json;

constexpr int kWidth = 1280;
constexpr int kHeight = 720;

// A UI block at the left edge, far from the subtitle band.
ScreenBlock ui(const std::string& text, int y) {
  constexpr Box kLeftColumn{.x = 20, .y = 0, .w = 200, .h = 30};
  Box box = kLeftColumn;
  box.y = y;
  return {.text = text, .confidence = 1, .box = box};
}

// Scene 3 shows ten blocks: a bottom-centred subtitle and nine UI texts. Scene 4 lost its OCR.
SessionDir session() {
  const OcrResult ocr{
      .image_w = kWidth,
      .image_h = kHeight,
      .blocks =
          {
              ui("도착 5분", 10),
              {
                  .text = "자막 한 줄",
                  .confidence = 1,
                  .box = {.x = 440, .y = 650, .w = 400, .h = 40},
              },
              ui("ui 2", 50),
              ui("ui 3", 90),
              ui("ui 4", 130),
              ui("ui 5", 170),
              ui("ui 6", 210),
              ui("ui 7", 250),
              ui("ui 8", 290),
              ui("ui 9", 330),
          },
  };
  const SessionDir s{
      .session_id = "a-20261128-123600",
      .snapshot =
          {
              .scenes =
                  {
                      {.scene_id = 3, .t_start_ms = 1000, .t_end_ms = 5000, .ocr = ocr},
                      {.scene_id = 4, .t_start_ms = 5000, .t_end_ms = 9000, .ocr = NoOcr::kDropped},
                  },
              .finals = {},
          },
      .intents = {},
      .script = {"도착까지 5분 남았습니다", "배터리는 80%입니다"},
      .input = AnalyzeInput{.video = "demo.mp4", .tts_audio = true, .tts_offset_ms = 1200},
      .wall = std::nullopt,
      .summary = SessionSummary{.wall_time_ms = 4500, .dropped_total = 0, .asr_gap_ms = 0},
      .media_end_ms = 9000,
      .ocr_skipped_scenes = 0,
  };
  return s;
}

// Check 0: heard as written but the screen lacks a term (cause content). Check 1: a substituted and
// an inserted word (cause tts). Check 2: nothing to compare (ok). One count mismatch in scene 3.
Report report() {
  const ScriptAlignment heard_as_written{
      .diffs = {{.kind = DiffKind::kMatch, .intended = "도착까지", .heard = "도착까지"}},
      .matched = 1,
      .substituted = 0,
      .missing = 0,
      .inserted = 0,
      .wer = 0,
      .coverage = 1,
      .actual_start_ms = std::nullopt,
      .actual_end_ms = std::nullopt,
  };
  const ScriptAlignment misheard{
      .diffs =
          {
              {.kind = DiffKind::kMatch, .intended = "배터리는", .heard = "배터리는", .t_ms = 5200},
              {
                  .kind = DiffKind::kSubstituted,
                  .intended = "80%입니다",
                  .heard = "팔십입니다",
                  .t_ms = 5600,
                  .similarity = 0.4F,
              },
              {.kind = DiffKind::kInserted, .intended = "", .heard = "음", .t_ms = 5900},
          },
      .matched = 1,
      .substituted = 1,
      .missing = 0,
      .inserted = 1,
      .wer = 1,
      .coverage = 0.5,
      .actual_start_ms = std::nullopt,
      .actual_end_ms = std::nullopt,
  };
  const SyncScore off_screen{
      .score = 0.25,
      .ok = false,
      .scene_id = 3,
      .terms =
          {
              {
                  .term = "도착",
                  .t_ms = 1600,
                  .match =
                      MatchedBlock{
                          .scene_id = 3,
                          .block = 0,
                          .ocr_text = "도착 5분",
                          .similarity = 0.95,
                      },
              },
              {.term = "남았", .t_ms = 2400, .match = std::nullopt},
          },
      .shift = ShiftProbe{.best_shift_ms = -3000, .score_at_best = 0.9},
  };
  const Report r{
      .checks =
          {
              {
                  .t_ms = 1500,
                  .speech =
                      SpeechCheck{
                          .unit = ScriptLine{.index = 0},
                          .intended = "도착까지 5분 남았습니다",
                          .alignment = heard_as_written,
                          .ok = true,
                      },
                  .heard =
                      Heard{
                          .text = "도착까지 5분 남았습니다",
                          .t_start_ms = 1500,
                          .t_end_ms = 3000,
                      },
                  .screen = off_screen,
                  .dtw_offset_ms = 3200,
                  .cause = Cause::kContent,
              },
              {
                  .t_ms = 5200,
                  .speech =
                      SpeechCheck{
                          .unit = ScriptLine{.index = 1},
                          .intended = "배터리는 80%입니다",
                          .alignment = misheard,
                          .ok = false,
                      },
                  .heard =
                      Heard{.text = "배터리는 팔십입니다 음", .t_start_ms = 5200, .t_end_ms = 6000},
                  .screen = NotComparable::kNoOcr,
                  .dtw_offset_ms = std::nullopt,
                  .cause = Cause::kTts,
              },
              {
                  .t_ms = 7000,
                  .speech = std::nullopt,
                  .heard = Heard{.text = "좋습니다", .t_start_ms = 7000, .t_end_ms = 7600},
                  .screen = NotComparable::kNoContentTerms,
                  .dtw_offset_ms = std::nullopt,
                  .cause = Cause::kNone,
              },
          },
      .findings =
          {
              {
                  .scene_id = 3,
                  .what =
                      CountMismatch{
                          .label = "급가속",
                          .summary_count = 2,
                          .list_items = 0,
                          .list_truncated = true,
                      },
                  .evidence = {{.block = 0, .text = "급가속 2회"}},
                  .confidence = 0.45,
              },
          },
      .items =
          {
              {
                  .t_ms = 1000,
                  .type = ItemType::kInternalConsistency,
                  .cause = Cause::kContent,
                  .severity = 1,
                  .index = 0,
              },
              {
                  .t_ms = 1500,
                  .type = ItemType::kContentSync,
                  .cause = Cause::kContent,
                  .severity = 0.75,
                  .index = 0,
              },
              {
                  .t_ms = 5200,
                  .type = ItemType::kSpeechFidelity,
                  .cause = Cause::kTts,
                  .severity = 0.5,
                  .index = 1,
              },
          },
  };
  return r;
}

json written(bool include_ok) {
  return json::parse(report_json(session(), report(), kThresholds, include_ok));
}

TEST(ReportJsonTest, ContentSyncItemCarriesTermsShiftProbeAndUiTextOnly) {
  const json item = written(false).at("items").at(1);
  EXPECT_EQ(item.at("t"), json::parse(R"({"t_ms":1500,"wall":null})"));
  EXPECT_EQ(item.at("type"), "content_sync");
  EXPECT_EQ(item.at("cause"), "content");
  EXPECT_DOUBLE_EQ(item.at("severity_score").get<double>(), 0.75);
  EXPECT_EQ(item.at("intended_text"), "도착까지 5분 남았습니다");
  EXPECT_EQ(item.at("heard_text"), "도착까지 5분 남았습니다");
  EXPECT_EQ(item.at("scene_id"), 3);
  // Eight UI texts in detection order; the subtitle is not screen text.
  EXPECT_EQ(item.at("screen_top_text"),
            json({"도착 5분", "ui 2", "ui 3", "ui 4", "ui 5", "ui 6", "ui 7", "ui 8"}));
  EXPECT_EQ(item.at("dtw_offset_ms"), 3200);
  EXPECT_EQ(item.at("code_evidence"), json::array());
  const json& evidence = item.at("evidence");
  EXPECT_EQ(evidence.at("cause"), "content");
  const json& speech = evidence.at("speech");
  EXPECT_EQ(speech.at("heard_text"), "도착까지 5분 남았습니다");
  EXPECT_EQ(speech.at("word_diffs"), json::array());  // match rows are left out
  EXPECT_EQ(speech.at("fidelity_ok"), true);
  EXPECT_TRUE(speech.at("delay_ms").is_null());  // a script line has no intended time
  EXPECT_TRUE(speech.at("overlap").is_null());
  const json& screen = evidence.at("screen");
  EXPECT_EQ(screen.at("comparable"), true);
  EXPECT_TRUE(screen.at("not_comparable_reason").is_null());
  // Heard 1500 to 3000, widened by window_ms: scene 3 only.
  EXPECT_EQ(screen.at("window"), json::parse(R"({"t0_ms":500,"t1_ms":4000,"deixis":"none"})"));
  ASSERT_EQ(screen.at("scenes").size(), 1U);
  const json& scene = screen.at("scenes").at(0);
  EXPECT_EQ(scene.at("scene_id"), 3);
  EXPECT_EQ(scene.at("t_start_ms"), 1000);
  EXPECT_EQ(scene.at("t_end_ms"), 5000);
  EXPECT_EQ(scene.at("top_text").size(), 9U);  // every UI text, the subtitle left out
  EXPECT_DOUBLE_EQ(screen.at("score").get<double>(), 0.25);
  EXPECT_EQ(screen.at("sync_ok"), false);
  EXPECT_EQ(screen.at("best_scene_id"), 3);
  EXPECT_EQ(screen.at("matched_terms"), json::parse(R"([{"term":"도착","block_id":"3:0",
                                                         "ocr_text":"도착 5분","similarity":0.95}])"));
  EXPECT_EQ(screen.at("unmatched_terms"), json({"남았"}));
  EXPECT_EQ(screen.at("shift_probe"),
            json::parse(R"({"best_shift_ms":-3000,"score_at_best":0.9})"));
  ASSERT_EQ(evidence.at("consistency").size(), 1U);
  EXPECT_EQ(evidence.at("consistency").at(0).at("finding_id"), "3:count_mismatch:0");
}

TEST(ReportJsonTest, SpeechFidelityItemListsTheDiffs) {
  const json item = written(false).at("items").at(2);
  EXPECT_EQ(item.at("type"), "speech_fidelity");
  EXPECT_EQ(item.at("cause"), "tts");
  EXPECT_TRUE(item.at("scene_id").is_null());
  EXPECT_EQ(item.at("screen_top_text"), json::array());
  EXPECT_TRUE(item.at("dtw_offset_ms").is_null());
  const json& speech = item.at("evidence").at("speech");
  EXPECT_DOUBLE_EQ(speech.at("coverage").get<double>(), 0.5);
  EXPECT_DOUBLE_EQ(speech.at("wer").get<double>(), 1.0);
  EXPECT_EQ(speech.at("fidelity_ok"), false);
  EXPECT_EQ(speech.at("word_diffs"), json::parse(R"([
      {"op":"substituted","intended":"80%입니다","heard":"팔십입니다","t_ms":5600},
      {"op":"inserted","intended":null,"heard":"음","t_ms":5900}])"));
  const json& screen = item.at("evidence").at("screen");
  EXPECT_EQ(screen.at("comparable"), false);
  EXPECT_EQ(screen.at("not_comparable_reason"), "no_ocr");
  EXPECT_TRUE(screen.at("score").is_null());
  EXPECT_TRUE(screen.at("sync_ok").is_null());
  EXPECT_TRUE(screen.at("best_scene_id").is_null());
  EXPECT_TRUE(screen.at("shift_probe").is_null());
  // Heard 5200 to 6000: scene 3 ends inside the window, scene 4 lost its OCR.
  ASSERT_EQ(screen.at("scenes").size(), 2U);
  EXPECT_EQ(screen.at("scenes").at(1).at("scene_id"), 4);
  EXPECT_EQ(screen.at("scenes").at(1).at("top_text"), json::array());
}

TEST(ReportJsonTest, CountMismatchFindingNamesItsClaimsAndBlocks) {
  const json item = written(false).at("items").at(0);
  EXPECT_EQ(item.at("t").at("t_ms"), 1000);
  EXPECT_EQ(item.at("type"), "internal_consistency");
  EXPECT_EQ(item.at("cause"), "content");
  EXPECT_TRUE(item.at("intended_text").is_null());
  EXPECT_TRUE(item.at("heard_text").is_null());
  EXPECT_EQ(item.at("scene_id"), 3);
  EXPECT_EQ(item.at("screen_top_text").size(), 8U);
  EXPECT_EQ(item.at("evidence"), json::parse(R"({
      "finding_id": "3:count_mismatch:0", "scene_id": 3, "rule_id": "count_mismatch",
      "kind": "count_mismatch", "message_key": "summary_count_vs_list",
      "expected": {"label": "급가속", "count": 2}, "observed": {"label": "급가속", "count": 0},
      "evidence": [{"block_id": "3:0", "text": "급가속 2회"}], "list_truncated": true,
      "confidence": 0.45})"));
}

TEST(ReportJsonTest, IncludeOkAddsTheOkChecksInTimeOrder) {
  const json problems = written(false).at("items");
  ASSERT_EQ(problems.size(), 3U);
  const json all = written(true).at("items");
  ASSERT_EQ(all.size(), 4U);
  const json& ok = all.at(3);
  EXPECT_EQ(ok.at("t").at("t_ms"), 7000);
  EXPECT_EQ(ok.at("type"), "content_sync");
  EXPECT_EQ(ok.at("cause"), "none");
  EXPECT_DOUBLE_EQ(ok.at("severity_score").get<double>(), 0);
  EXPECT_TRUE(ok.at("intended_text").is_null());
  EXPECT_EQ(ok.at("heard_text"), "좋습니다");
  EXPECT_TRUE(ok.at("evidence").at("speech").is_null());  // a heard sentence: no comparison 1
  EXPECT_EQ(ok.at("evidence").at("screen").at("not_comparable_reason"), "no_content_terms");
}

TEST(ReportJsonTest, SummaryCountsProblemsAndCoverage) {
  const json out = written(true);
  EXPECT_EQ(out.at("session_id"), "a-20261128-123600");
  EXPECT_EQ(out.at("partial"), false);
  EXPECT_TRUE(out.at("next_cursor").is_null());
  const json& summary = out.at("summary");
  EXPECT_EQ(summary.at("duration_ms"), 9000);
  EXPECT_EQ(summary.at("checks_total"), 3);
  EXPECT_EQ(summary.at("checks_not_comparable"), 2);
  EXPECT_EQ(summary.at("issues_by_type"), json::parse(R"({"content_sync":1,
      "internal_consistency":1,"speech_fidelity":1})"));
  EXPECT_EQ(summary.at("issues_by_cause"), json::parse(R"({"content":2,"tts":1})"));
  EXPECT_DOUBLE_EQ(summary.at("coverage").at("ocr_scene_ratio").get<double>(), 0.5);
  EXPECT_EQ(summary.at("coverage").at("asr_gap_ms"), 0);
  EXPECT_EQ(summary.at("coverage").at("ocr_skipped_scenes"), 0);
}

TEST(ReportJsonTest, AnalyzeRunsCarryInputAndProcessing) {
  const json out = written(false);
  EXPECT_EQ(out.at("input"), json::parse(R"({"video":"demo.mp4","duration_ms":9000,
      "audio_source":"tts_file","tts_offset_ms":1200,"script":"text_only"})"));
  EXPECT_EQ(out.at("processing"),
            json::parse(R"({"wall_time_ms":4500,"realtime_factor":2.0,"dropped_total":0})"));

  SessionDir live = session();
  live.input.reset();
  const json report_only = json::parse(report_json(live, report(), kThresholds, false));
  EXPECT_FALSE(report_only.contains("input"));
  EXPECT_FALSE(report_only.contains("processing"));
}

// session.json gives the session's wall clock; at speed 2 a media ms is half a wall ms.
TEST(ReportJsonTest, ItemTimesCarryWallTimeFromTheSessionClock) {
  constexpr std::int64_t kHeardMs = 1500;
  SessionDir live = session();
  const auto start = proto::parse_time("2026-11-28T11:27:00.000Z");
  ASSERT_TRUE(start.has_value());
  live.wall = proto::WallClock{
      .start = std::get<proto::WallTime>(start.value_or(proto::TimeArg{})),
      .speed = 2,
  };
  Report r = report();
  SpeechCheck heard = r.checks.at(0).speech.value_or(SpeechCheck{});
  heard.alignment.actual_start_ms = kHeardMs;
  r.checks.at(0).speech = heard;
  const json items = json::parse(report_json(live, r, kThresholds, false)).at("items");
  EXPECT_EQ(items.at(0).at("t"), json::parse(R"({"t_ms":1000,"wall":"2026-11-28T11:27:00.500Z"})"));
  const json& speech = items.at(1).at("evidence").at("speech");
  EXPECT_EQ(speech.at("actual_start").at("wall"), "2026-11-28T11:27:00.750Z");
  EXPECT_TRUE(speech.at("actual_end").is_null());
}

// An intent unit reports its delay and the stretch it shares with another intent (6.6).
TEST(ReportJsonTest, IntentEvidenceCarriesDelayAndOverlap) {
  const IntentTiming timing{
      .intent_id = 7,
      .delay_ms = 350,
      .overlap = Overlap{.with_utterance_id = 4, .overlap_ms = 120},
  };
  Report r = report();
  SpeechCheck intent = r.checks.at(1).speech.value_or(SpeechCheck{});
  intent.unit = timing;
  r.checks.at(1).speech = intent;
  const json items = json::parse(report_json(session(), r, kThresholds, false)).at("items");
  const json& speech = items.at(2).at("evidence").at("speech");
  EXPECT_EQ(speech.at("delay_ms"), 350);
  EXPECT_EQ(speech.at("overlap"), json::parse(R"({"with_utterance_id":4,"overlap_ms":120})"));
}

// While the session runs there is no summary.json: the report is partial and leaves out what only
// the summary knows.
TEST(ReportJsonTest, LiveSessionIsPartialWithoutProcessingOrAsrGap) {
  constexpr std::uint64_t kSkipped = 2;
  SessionDir live = session();
  live.summary.reset();
  live.ocr_skipped_scenes = kSkipped;
  const json out = json::parse(report_json(live, report(), kThresholds, false));
  EXPECT_EQ(out.at("partial"), true);
  EXPECT_FALSE(out.contains("processing"));
  EXPECT_FALSE(out.contains("input"));
  EXPECT_TRUE(out.at("summary").at("coverage").at("asr_gap_ms").is_null());
  EXPECT_EQ(out.at("summary").at("coverage").at("ocr_skipped_scenes"), kSkipped);
}

TEST(ReportJsonTest, EchoesEveryThresholdByItsCppName) {
  constexpr double kTunedSync = 0.6;
  Thresholds tuned = kThresholds;
  tuned.sync = kTunedSync;
  const json echoed = json::parse(report_json(session(), report(), tuned, false)).at("thresholds");
  EXPECT_EQ(echoed.size(), 9U);
  EXPECT_DOUBLE_EQ(echoed.at("sync").get<double>(), kTunedSync);
  EXPECT_EQ(echoed.at("window_ms"), kThresholds.window_ms);
  EXPECT_DOUBLE_EQ(echoed.at("dtw_lambda_per_s").get<double>(), kThresholds.dtw_lambda_per_s);
  EXPECT_EQ(echoed.at("count_mismatch"), false);
}

// Scene ids need not start at 0: the first scene here starts after the sentence ends, so no scene
// was playing when it was heard and none matched it.
TEST(ReportJsonTest, SentenceHeardBeforeTheFirstSceneNamesNoScene) {
  constexpr std::int64_t kFirstSceneId = 5;
  constexpr std::int64_t kFirstSceneMs = 2600;
  constexpr std::int64_t kHeardMs = 1500;
  constexpr std::int64_t kWordMs = 250;
  SessionDir s = session();
  Scene first = s.snapshot.scenes.at(0);
  first.scene_id = kFirstSceneId;
  first.t_start_ms = kFirstSceneMs;
  s.snapshot.scenes = {first};
  Utterance heard;
  heard.t_start_ms = kHeardMs;
  heard.text = "점수 기록은 남기지 않습니다";
  heard.final = FinalInfo{};
  std::int64_t t = kHeardMs;
  for (const char* word : {"점수", "기록은", "남기지", "않습니다"}) {
    heard.words.push_back({.text = word, .t_start_ms = t, .t_end_ms = t + kWordMs, .prob = 1});
    t += kWordMs;
  }
  heard.t_end_ms = t;
  s.snapshot.finals = {heard};
  s.script = {};
  const json items = json::parse(report_json(s, analyze(s.snapshot, HeardSentences{}, kThresholds),
                                             kThresholds, false))
                         .at("items");
  ASSERT_EQ(items.size(), 1U);
  EXPECT_TRUE(items.at(0).at("scene_id").is_null());
  EXPECT_EQ(items.at(0).at("screen_top_text"), json::array());
  EXPECT_TRUE(items.at(0).at("evidence").at("screen").at("best_scene_id").is_null());
}

}  // namespace
}  // namespace democue::compare
