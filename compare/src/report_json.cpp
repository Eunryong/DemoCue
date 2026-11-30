#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/compare/screen_view.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/snapshot.h"
#include "democue/compare/wire.h"
#include "thresholds_json.h"  // IWYU pragma: keep (Thresholds to_json)

namespace democue::compare {

// The wire names of report.json (design.md 8.8).
NLOHMANN_JSON_SERIALIZE_ENUM(Cause, {
                                        {Cause::kNone, "none"},
                                        {Cause::kTts, "tts"},
                                        {Cause::kScreenTiming, "screen_timing"},
                                        {Cause::kContent, "content"},
                                        {Cause::kUnknown, "unknown"},
                                    })
NLOHMANN_JSON_SERIALIZE_ENUM(ItemType, {
                                           {ItemType::kSpeechFidelity, "speech_fidelity"},
                                           {ItemType::kContentSync, "content_sync"},
                                           {ItemType::kInternalConsistency, "internal_consistency"},
                                       })
NLOHMANN_JSON_SERIALIZE_ENUM(NotComparable,
                             {
                                 {NotComparable::kIntroHint, "intro_hint"},
                                 {NotComparable::kNoContentTerms, "no_content_terms"},
                                 {NotComparable::kNoScreenText, "no_screen_text"},
                                 {NotComparable::kNoOcr, "no_ocr"},
                             })

namespace {

// Insertion order, so the report reads in the order of the wire format.
using json = nlohmann::ordered_json;

// UI texts shown per item (report-wire.md screen_top_text).
constexpr std::size_t kScreenTopTexts = 8;

struct FindingNames {
  std::string_view kind;
  std::string_view message_key;
};

// Indexed by the alternative of ConsistencyFinding::what (design.md 8.10).
constexpr std::array<FindingNames, 3> kFindingNames{
    {
        {.kind = "count_mismatch", .message_key = "summary_count_vs_list"},
        {.kind = "exclusive_states", .message_key = "exclusive_states"},
        {.kind = "value_mismatch", .message_key = "same_label_two_values"},
    },
};
static_assert(kFindingNames.size() == std::variant_size_v<decltype(ConsistencyFinding::what)>);

std::string block_id(std::int64_t scene_id, std::size_t block) {
  return std::format("{}:{}", scene_id, block);
}

template <class T>
json or_null(const std::optional<T>& value) {
  return value ? json(*value) : json(nullptr);
}

std::string wire(const auto& value) { return json(value).template get<std::string>(); }

json speech_json(const SpeechCheck& speech) {
  json diffs = json::array();
  for (const WordDiff& d : speech.alignment.diffs) {
    if (d.kind != DiffKind::kMatch) {
      diffs.push_back(json{
          {"op", wire_name(d.kind)},
          {"intended", d.intended},
          {"heard", d.heard},
          {"t_ms", d.t_ms},
      });
    }
  }
  return {
      {"coverage", speech.alignment.coverage},
      {"wer", speech.alignment.wer},
      {"ok", speech.ok},
      {"diffs", diffs},
  };
}

json sync_json(const SyncScore& sync) {
  json matched = json::array();
  json unmatched = json::array();
  for (const TermEvidence& term : sync.terms) {
    if (!term.match) {
      unmatched.push_back(term.term);
      continue;
    }
    matched.push_back(json{
        {"term", term.term},
        {"t_ms", term.t_ms},
        {"block_id", block_id(term.match->scene_id, term.match->block)},
        {"ocr_text", term.match->ocr_text},
        {"similarity", term.match->similarity},
    });
  }
  json shift = nullptr;
  if (sync.shift) {
    shift = json{
        {"best_shift_ms", sync.shift->best_shift_ms},
        {"score_at_best", sync.shift->score_at_best},
    };
  }
  return {
      {"comparable", true},
      {"not_comparable_reason", nullptr},
      {"score", sync.score},
      {"sync_ok", sync.ok},
      {"best_scene_id", or_null(sync.scene_id)},
      {"matched_terms", matched},
      {"unmatched_terms", unmatched},
      {"shift_probe", shift},
  };
}

json screen_json(const ContentSync& screen) {
  if (const auto* sync = std::get_if<SyncScore>(&screen)) {
    return sync_json(*sync);
  }
  return {
      {"comparable", false},
      {"not_comparable_reason", std::get<NotComparable>(screen)},
      {"score", nullptr},
      {"sync_ok", nullptr},
      {"best_scene_id", nullptr},
      {"matched_terms", json::array()},
      {"unmatched_terms", json::array()},
      {"shift_probe", nullptr},
  };
}

json screen_top_text(const Snapshot& snapshot, std::optional<std::int64_t> scene_id,
                     const Thresholds& thresholds) {
  if (!scene_id) {
    return json::array();
  }
  const auto scene = std::ranges::find(snapshot.scenes, *scene_id, &Scene::scene_id);
  assert(scene != snapshot.scenes.end());  // the report was computed from this snapshot
  const auto* ocr = std::get_if<OcrResult>(&scene->ocr);
  return ocr != nullptr ? json(top_text(view_screen(*scene_id, *ocr, thresholds), kScreenTopTexts))
                        : json::array();
}

json line_json(const NarrationCheck& check) {
  const auto* line = check.speech ? std::get_if<ScriptLine>(&check.speech->unit) : nullptr;
  return line != nullptr ? json(line->index) : json(nullptr);
}

json check_item(const SessionDir& session, const NarrationCheck& check, const ReportItem& item,
                const Thresholds& thresholds) {
  const auto* sync = std::get_if<SyncScore>(&check.screen);
  const std::optional<std::int64_t> scene_id = sync != nullptr ? sync->scene_id : std::nullopt;
  const json speech = check.speech ? speech_json(*check.speech) : json(nullptr);
  return {
      {"t", {{"t_ms", item.t_ms}, {"wall", nullptr}}},
      {"type", item.type},
      {"cause", item.cause},
      {"severity_score", item.severity},
      {"intended_text", check.speech ? json(check.speech->intended) : json(nullptr)},
      {"heard_text", check.heard ? json(check.heard->text) : json(nullptr)},
      {"scene_id", or_null(scene_id)},
      {"screen_top_text", screen_top_text(session.snapshot, scene_id, thresholds)},
      {"dtw_offset_ms", or_null(check.dtw_offset_ms)},
      {"code_evidence", json::array()},
      {
          "evidence",
          {
              {"line", line_json(check)},
              {"speech", speech},
              {"screen", screen_json(check.screen)},
          },
      },
  };
}

struct Claims {
  json expected;
  json observed;
  bool list_truncated = false;
};

Claims claims(const CountMismatch& m) {
  return {
      .expected = {{"label", m.label}, {"count", m.summary_count}},
      .observed = {{"label", m.label}, {"count", m.list_items}},
      .list_truncated = m.list_truncated,
  };
}

Claims claims(const ExclusiveStates& s) {
  return {.expected = {{"state", s.first}}, .observed = {{"state", s.second}}};
}

Claims claims(const ValueMismatch& v) {
  return {
      .expected = {{"label", v.label}, {"value", v.first}},
      .observed = {{"label", v.label}, {"value", v.second}},
  };
}

}  // namespace

nlohmann::ordered_json finding_json(std::span<const ConsistencyFinding> findings,
                                    std::size_t index) {
  const ConsistencyFinding& f = findings[index];
  const FindingNames& names = kFindingNames.at(f.what.index());
  // n numbers the findings of one kind within a scene (design.md 6.7 finding_id).
  const auto n = std::ranges::count_if(findings | std::views::take(index), [&](const auto& g) {
    return g.scene_id == f.scene_id && g.what.index() == f.what.index();
  });
  json evidence = json::array();
  for (const Evidence& e : f.evidence) {
    evidence.push_back(json{{"block_id", block_id(f.scene_id, e.block)}, {"text", e.text}});
  }
  const Claims c = std::visit([](const auto& what) { return claims(what); }, f.what);
  return {
      {"finding_id", std::format("{}:{}:{}", f.scene_id, names.kind, n)},
      {"scene_id", f.scene_id},
      {"rule_id", names.kind},
      {"kind", names.kind},
      {"message_key", names.message_key},
      {"expected", c.expected},
      {"observed", c.observed},
      {"evidence", evidence},
      {"list_truncated", c.list_truncated},
      {"confidence", f.confidence},
  };
}

namespace {

json finding_item(const SessionDir& session, const Report& report, const ReportItem& item,
                  const Thresholds& thresholds) {
  const std::int64_t scene_id = report.findings.at(item.index).scene_id;
  return {
      {"t", {{"t_ms", item.t_ms}, {"wall", nullptr}}},
      {"type", item.type},
      {"cause", item.cause},
      {"severity_score", item.severity},
      {"intended_text", nullptr},
      {"heard_text", nullptr},
      {"scene_id", scene_id},
      {"screen_top_text", screen_top_text(session.snapshot, scene_id, thresholds)},
      {"dtw_offset_ms", nullptr},
      {"code_evidence", json::array()},
      {"evidence", finding_json(report.findings, item.index)},
  };
}

// The problem items, and with include_ok every check without a problem, in time order.
std::vector<ReportItem> listed_items(const Report& report, bool include_ok) {
  std::vector<ReportItem> items = report.items;
  if (include_ok) {
    for (std::size_t i = 0; i < report.checks.size(); ++i) {
      if (report.checks.at(i).cause == Cause::kNone) {
        items.push_back({
            .t_ms = report.checks.at(i).t_ms,
            .type = ItemType::kContentSync,
            .cause = Cause::kNone,
            .severity = 0,
            .index = i,
        });
      }
    }
    std::ranges::stable_sort(items, {}, &ReportItem::t_ms);
  }
  return items;
}

json summary_json(const SessionDir& session, const Report& report) {
  std::map<std::string, int> by_type;
  std::map<std::string, int> by_cause;
  for (const ReportItem& item : report.items) {
    ++by_type.try_emplace(wire(item.type), 0).first->second;
    ++by_cause.try_emplace(wire(item.cause), 0).first->second;
  }
  const auto& scenes = session.snapshot.scenes;
  const auto ocred = std::ranges::count_if(
      scenes, [](const Scene& s) { return std::holds_alternative<OcrResult>(s.ocr); });
  // No scenes (an audio-only session) means no OCR coverage, not full coverage.
  const double ocr_ratio =
      scenes.empty() ? 0.0 : static_cast<double>(ocred) / static_cast<double>(scenes.size());
  return {
      {"duration_ms", session.media_end_ms},
      {"checks_total", report.checks.size()},
      {
          "checks_not_comparable",
          std::ranges::count_if(report.checks,
                                [](const NarrationCheck& c) {
                                  return std::holds_alternative<NotComparable>(c.screen);
                                }),
      },
      {"issues_by_type", by_type},
      {"issues_by_cause", by_cause},
      {
          "coverage",
          {
              {"ocr_scene_ratio", ocr_ratio},
              // Unknown until summary.json: the live log does not carry the ASR's skipped audio.
              {"asr_gap_ms", session.summary ? json(session.summary->asr_gap_ms) : json(nullptr)},
              {"ocr_skipped_scenes", session.ocr_skipped_scenes},
          },
      },
  };
}

json processing_json(const SessionDir& session, const SessionSummary& summary) {
  // An empty video takes no time; its factor is 0 rather than a division by zero.
  const double realtime_factor =
      summary.wall_time_ms > 0
          ? static_cast<double>(session.media_end_ms) / static_cast<double>(summary.wall_time_ms)
          : 0.0;
  return {
      {"wall_time_ms", summary.wall_time_ms},
      {"realtime_factor", realtime_factor},
      {"dropped_total", summary.dropped_total},
  };
}

json input_json(const SessionDir& session, const AnalyzeInput& input) {
  return {
      {"video", input.video},
      {"duration_ms", session.media_end_ms},
      {"audio_source", input.tts_audio ? "tts_file" : "video_track"},
      {"tts_offset_ms", input.tts_offset_ms},
      {"script", session.script.empty() ? "none" : "text_only"},
  };
}

}  // namespace

std::string report_json(const SessionDir& session, const Report& report,
                        const Thresholds& thresholds, bool include_ok) {
  json out = {{"session_id", session.session_id}, {"partial", !session.summary}};
  // analyze.json is written after the run, so an analysis always has its summary.json.
  if (session.input && session.summary) {
    out.update(json{
        {"input", input_json(session, *session.input)},
        {"processing", processing_json(session, *session.summary)},
    });
  }
  json items = json::array();
  for (const ReportItem& item : listed_items(report, include_ok)) {
    items.push_back(item.type == ItemType::kInternalConsistency
                        ? finding_item(session, report, item, thresholds)
                        : check_item(session, report.checks.at(item.index), item, thresholds));
  }
  out.update(json{
      {"summary", summary_json(session, report)},
      {"thresholds", thresholds},
      {"items", items},
      {"next_cursor", nullptr},
  });
  return out.dump();
}

}  // namespace democue::compare
