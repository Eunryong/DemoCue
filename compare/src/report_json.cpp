#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

#include "cause_json.h"  // IWYU pragma: keep (Cause to_json)
#include "democue/compare/report.h"
#include "democue/compare/screen_view.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/snapshot.h"
#include "democue/compare/wire.h"
#include "democue/protocol/commands.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "thresholds_json.h"  // IWYU pragma: keep (Thresholds to_json)

namespace democue::compare {

// The wire names of report.json (design.md 8.8).
NLOHMANN_JSON_SERIALIZE_ENUM(ItemType, {
                                           {ItemType::kSpeechFidelity, "speech_fidelity"},
                                           {ItemType::kContentSync, "content_sync"},
                                           {ItemType::kInternalConsistency, "internal_consistency"},
                                           {ItemType::kPipelineGap, "pipeline_gap"},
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

// What a report item says beyond its time, type, cause and severity (design.md 8.8).
struct ItemBody {
  json intended_text = nullptr;
  json heard_text = nullptr;
  std::optional<std::int64_t> scene_id;
  json dtw_offset_ms = nullptr;
  json evidence;
};

json item_json(const SessionDir& session, const ReportItem& item, const Thresholds& thresholds,
               const ItemBody& body) {
  return {
      {"t", timestamp(item.t_ms, session.wall)},
      {"type", item.type},
      {"cause", item.cause},
      {"severity_score", item.severity},
      {"intended_text", body.intended_text},
      {"heard_text", body.heard_text},
      {"scene_id", or_null(body.scene_id)},
      {"screen_top_text", screen_top_text(session.snapshot, body.scene_id, thresholds)},
      {"dtw_offset_ms", body.dtw_offset_ms},
      {"code_evidence", json::array()},
      {"evidence", body.evidence},
  };
}

json check_item(const SessionDir& session, const Report& report, const ReportItem& item,
                const Thresholds& thresholds) {
  const NarrationCheck& check = report.checks.at(item.index);
  const auto* sync = std::get_if<SyncScore>(&check.screen);
  return item_json(session, item, thresholds,
                   {
                       .intended_text = check.speech ? json(check.speech->intended) : json(nullptr),
                       .heard_text = check.heard ? json(check.heard->text) : json(nullptr),
                       .scene_id = sync != nullptr ? sync->scene_id : std::nullopt,
                       .dtw_offset_ms = or_null(check.dtw_offset_ms),
                       .evidence = check_data(check, session.snapshot, report.findings, thresholds,
                                              session.wall),
                   });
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
  const ConsistencyFinding& f = findings.subspan(index).front();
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
  return item_json(session, item, thresholds,
                   {
                       .scene_id = report.findings.at(item.index).scene_id,
                       .evidence = finding_json(report.findings, item.index),
                   });
}

// A scene whose OCR was dropped under real-time backpressure: "no mismatch" there means "not
// checked" (6.8 pipeline_gap). The log does not say why it was dropped, so the cause is unknown.
json gap_item(const SessionDir& session, const ReportItem& item, const Thresholds& thresholds) {
  const Scene& scene = session.snapshot.scenes.at(item.index);
  return item_json(session, item, thresholds,
                   {
                       .scene_id = scene.scene_id,
                       .evidence =
                           {
                               {"gap", "ocr_dropped"},
                               {"scene_id", scene.scene_id},
                               {"t_start_ms", scene.t_start_ms},
                               {"t_end_ms", scene.t_end_ms},
                           },
                   });
}

json listed_item(const SessionDir& session, const Report& report, const ReportItem& item,
                 const Thresholds& thresholds) {
  switch (item.type) {
    case ItemType::kInternalConsistency:
      return finding_item(session, report, item, thresholds);
    case ItemType::kPipelineGap:
      return gap_item(session, item, thresholds);
    case ItemType::kSpeechFidelity:
    case ItemType::kContentSync:
      break;
  }
  return check_item(session, report, item, thresholds);
}

// analyze()'s problem items and a pipeline_gap per scene whose OCR was dropped, in time order.
std::vector<ReportItem> problem_items(const SessionDir& session, const Report& report) {
  std::vector<ReportItem> items = report.items;
  const auto& scenes = session.snapshot.scenes;
  for (std::size_t i = 0; i < scenes.size(); ++i) {
    const auto* lost = std::get_if<NoOcr>(&scenes.at(i).ocr);
    if (lost != nullptr && *lost == NoOcr::kDropped) {
      items.push_back({
          .t_ms = scenes.at(i).t_start_ms,
          .type = ItemType::kPipelineGap,
          .cause = Cause::kUnknown,
          .severity = 1,
          .index = i,
      });
    }
  }
  std::ranges::stable_sort(items, {}, &ReportItem::t_ms);
  return items;
}

// The problem items, and with include_ok every check without a problem, in time order.
std::vector<ReportItem> listed_items(std::vector<ReportItem> items, const Report& report,
                                     bool include_ok) {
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

// Indexed by proto::ItemType; both list design.md 8.8's types in the same order.
constexpr std::array<ItemType, 4> kItemTypes{
    ItemType::kSpeechFidelity,
    ItemType::kContentSync,
    ItemType::kInternalConsistency,
    ItemType::kPipelineGap,
};

bool selected(const ReportItem& item, const proto::ReportQuery& query) {
  const bool typed = query.types.empty() || std::ranges::any_of(query.types, [&](auto type) {
                       return kItemTypes.at(static_cast<std::size_t>(type)) == item.type;
                     });
  return typed && item.severity >= query.min_severity;
}

// The offset a "o:<offset>" cursor names (design.md 8.8 next_cursor); nullopt if it names none.
std::optional<std::size_t> cursor_offset(const std::optional<std::string>& cursor) {
  constexpr std::string_view kPrefix = "o:";
  if (!cursor) {
    return 0;
  }
  if (!cursor->starts_with(kPrefix)) {
    return std::nullopt;
  }
  const std::string_view digits = std::string_view(*cursor).substr(kPrefix.size());
  std::size_t offset = 0;
  const auto* end = std::to_address(digits.end());
  const auto [last, error] = std::from_chars(std::to_address(digits.begin()), end, offset);
  return error == std::errc{} && last == end ? std::optional(offset) : std::nullopt;
}

json summary_json(const SessionDir& session, const Report& report,
                  std::span<const ReportItem> problems) {
  std::map<std::string, int> by_type;
  std::map<std::string, int> by_cause;
  for (const ReportItem& item : problems) {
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

proto::Reply report_reply(const SessionDir& session, const Report& report,
                          const Thresholds& thresholds, const proto::ReportArgs& args) {
  const std::optional<std::size_t> offset = cursor_offset(args.cursor);
  if (!offset) {
    const auto& spec = proto::kCommands.at(static_cast<std::size_t>(proto::Command::kReport));
    return proto::Error{
        .code = proto::ErrorCode::kInvalidArgument,
        .message = "--cursor: not a next_cursor of an earlier report",
        .details = {{"flag", "--cursor"}, {"usage", proto::usage(spec)}},
    };
  }
  const std::vector<ReportItem> problems = problem_items(session, report);
  std::vector<ReportItem> items = listed_items(problems, report, args.query.include_ok);
  std::erase_if(items, [&](const ReportItem& item) { return !selected(item, args.query); });
  const std::size_t first = std::min(*offset, items.size());
  const std::size_t last =
      first + std::min(items.size() - first, static_cast<std::size_t>(args.query.limit));
  json page = json::array();
  for (const ReportItem& item : std::span(items).subspan(first, last - first)) {
    page.push_back(listed_item(session, report, item, thresholds));
  }
  json out = {{"session_id", session.session_id}, {"partial", !session.summary}};
  // analyze.json is written after the run, so an analysis always has its summary.json.
  if (session.input && session.summary) {
    out.update(json{
        {"input", input_json(session, *session.input)},
        {"processing", processing_json(session, *session.summary)},
    });
  }
  out.update(json{
      {"summary", summary_json(session, report, problems)},
      {"thresholds", thresholds},
      {"items", page},
      {"next_cursor", last < items.size() ? json(std::format("o:{}", last)) : json(nullptr)},
  });
  return out;
}

}  // namespace democue::compare
