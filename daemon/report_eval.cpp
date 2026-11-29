#include "report_eval.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "asr_eval.h"

namespace democue::dev {

namespace {

using nlohmann::json;

constexpr std::array<std::string_view, 5> kCauses{
    "none", "tts", "screen_timing", "content", "unknown",
};

LineType line_type(const std::string& name) {
  constexpr std::array<std::pair<std::string_view, LineType>, 4> kNames{{
      {"none", LineType::none},
      {"excluded", LineType::excluded},
      {"speech_fidelity", LineType::speech_fidelity},
      {"content_sync", LineType::content_sync},
  }};  // NOLINT(readability-trailing-comma): the outer braces are std::array's own aggregate
  const auto* it = std::ranges::find(kNames, name, &std::pair<std::string_view, LineType>::first);
  if (it == kNames.end()) {
    throw std::runtime_error("unknown expected_type " + name);
  }
  return it->second;
}

LabeledUnit parse_unit(const json& u) {
  LabeledUnit unit{
      .t_start_ms = u.at("t_start_ms").get<std::int64_t>(),
      .t_end_ms = u.at("t_end_ms").get<std::int64_t>(),
      .expected = line_type(u.at("expected_type").get<std::string>()),
      .causes = u.at("expected_cause").get<std::vector<std::string>>(),
      .diffs = {},
      .detectable = u.value("detectable", true),
  };
  std::string cells;
  for (const json& d : u.value("expected_diffs", json::array())) {
    cells += d.get<std::string>() + ' ';
  }
  unit.diffs = expected_labels(cells);
  return unit;
}

std::vector<std::string> speech_diffs(const json& speech) {
  std::vector<std::string> out;
  if (speech.is_null()) {
    return out;
  }
  for (const json& d : speech.at("diffs")) {
    out.push_back(diff_label(d.at("op").get<std::string>(), d.at("intended").get<std::string>(),
                             d.at("heard").get<std::string>()));
  }
  return out;
}

void add_item(const json& item, Report& report) {
  const std::int64_t t_ms = item.at("t").at("t_ms").get<std::int64_t>();
  const auto type = item.at("type").get<std::string>();
  const auto cause = item.at("cause").get<std::string>();
  if (std::ranges::find(kCauses, cause) == kCauses.end()) {
    throw std::runtime_error("unknown cause " + cause);
  }
  if (type == "internal_consistency") {
    report.findings.push_back(
        {.t_ms = t_ms, .kind = item.at("evidence").at("kind").get<std::string>()});
  } else if (type == "speech_fidelity" || type == "content_sync") {
    if (cause == "none") {
      ++report.ok_checks;
      return;
    }
    report.problems.push_back({
        .t_ms = t_ms,
        .type = line_type(type),
        .cause = cause,
        .diffs = speech_diffs(item.at("evidence").at("speech")),
    });
  } else if (type != "pipeline_gap") {
    throw std::runtime_error("unknown item type " + type);
  }
}

}  // namespace

RunLabels parse_run_labels(std::string_view text) {
  const json j = json::parse(text);
  RunLabels labels{
      .variant = j.at("variant").get<std::string>(),
      .set = j.at("set").get<std::string>(),
      .split = j.at("split").get<std::string>(),
      .units = {},
      .scenes = {},
  };
  for (const json& u : j.at("units")) {
    labels.units.push_back(parse_unit(u));
  }
  for (const json& s : j.at("scenes")) {
    LabeledScene& scene = labels.scenes.emplace_back(LabeledScene{
        .shot = s.at("shot").get<std::string>(),
        .t_start_ms = s.at("t_start_ms").get<std::int64_t>(),
        .t_end_ms = s.at("t_end_ms").get<std::int64_t>(),
        .finding_kinds = {},
    });
    for (const json& f : s.at("expected_findings")) {
      scene.finding_kinds.push_back(f.at("kind").get<std::string>());
    }
  }
  return labels;
}

Report parse_report(std::string_view text) {
  const json j = json::parse(text);
  Report report;
  report.duration_ms = j.at("summary").at("duration_ms").get<std::int64_t>();
  if (j.contains("processing")) {
    report.dropped_total = j.at("processing").at("dropped_total").get<std::int64_t>();
  }
  for (const json& item : j.at("items")) {
    ++report.items;
    add_item(item, report);
  }
  return report;
}

}  // namespace democue::dev
