#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>

#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/snapshot.h"
#include "democue/compare/wire.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/request.h"
#include "democue/speech.h"

// One session and its hand-built Report for the report_reply tests.
namespace democue::compare::report_fixture {

using nlohmann::json;

inline constexpr int kWidth = 1280;
inline constexpr int kHeight = 720;

// A UI block at the left edge, far from the subtitle band.
inline ScreenBlock ui(const std::string& text, int y) {
  constexpr Box kLeftColumn{.x = 20, .y = 0, .w = 200, .h = 30};
  Box box = kLeftColumn;
  box.y = y;
  return {.text = text, .confidence = 1, .box = box};
}

// Scene 3 shows ten blocks: a bottom-centred subtitle and nine UI texts. Scene 4 lost its OCR.
inline SessionDir session() {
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
      .pictures = {},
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
inline Report report() {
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
                  .picture = std::nullopt,
              },
              {.term = "남았", .t_ms = 2400, .match = std::nullopt, .picture = std::nullopt},
              {
                  .term = "지도",
                  .t_ms = 2800,
                  .match = std::nullopt,
                  .picture =
                      MatchedPicture{
                          .scene_id = 3,
                          .picture =
                              {
                                  .cls = "map",
                                  .score = 0.25F,
                                  .box = {.x = 1, .y = 2, .w = 3, .h = 4},
                              },
                      },
              },
          },
      .shift = ShiftProbe{.best_shift_ms = -3000, .score_at_best = 0.9},
  };
  const SyncScore misread{
      .score = 0.4,
      .ok = false,
      .scene_id = 3,
      .terms =
          {
              {
                  .term = "배터리",
                  .t_ms = 5200,
                  .match =
                      MatchedBlock{
                          .scene_id = 3,
                          .block = 1,
                          .ocr_text = "배터리 80%",
                          .similarity = 0.9,
                      },
                  .picture = std::nullopt,
              },
              {.term = "80%", .t_ms = 5600, .match = std::nullopt, .picture = std::nullopt},
          },
      .shift = std::nullopt,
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
                  .screen = UnreadShortfall{.read = misread},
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

inline proto::ReportArgs every_item(bool include_ok) {
  constexpr std::int64_t kMaxLimit = 1000;  // design.md 8.8 --limit
  return {
      .query = {.types = {}, .min_severity = 0, .include_ok = include_ok, .limit = kMaxLimit},
      .cursor = std::nullopt,
      .out = {},  // the session directory is known; no session list is read
  };
}

// report_reply's data, as plain JSON for comparisons.
inline json data(const SessionDir& s, const Report& r, const proto::ReportArgs& args,
                 const Thresholds& thresholds = kThresholds) {
  const proto::Reply reply = report_reply(s, r, thresholds, args);
  return json::parse(std::get<nlohmann::ordered_json>(reply).dump());
}

inline json data(const SessionDir& s, const Report& r) { return data(s, r, every_item(false)); }

inline json written(bool include_ok) { return data(session(), report(), every_item(include_ok)); }

}  // namespace democue::compare::report_fixture
