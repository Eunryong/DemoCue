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
#include "democue/shared/report_names.h"
#include "democue/shared/wire_name.h"

namespace democue::dev {

namespace {

using nlohmann::json;

constexpr std::int64_t kWindowMs = 1000;  // design.md 10.2: within ±1 s of the labeled line

LineType line_type(const std::string& name) {
  constexpr std::array<std::pair<std::string_view, LineType>, 4> kNames{{
      {"none", LineType::none},
      {"excluded", LineType::excluded},
      {wire_name(ItemType::kSpeechFidelity), LineType::speech_fidelity},
      {wire_name(ItemType::kContentSync), LineType::content_sync},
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

// A word_diffs side is null where the word does not exist (inserted, missing); diff_label takes
// that side as empty.
std::string side(const json& word) { return word.is_null() ? "" : word.get<std::string>(); }

std::vector<std::string> speech_diffs(const json& speech) {
  std::vector<std::string> out;
  if (speech.is_null()) {
    return out;
  }
  for (const json& d : speech.at("word_diffs")) {
    out.push_back(
        diff_label(d.at("op").get<std::string>(), side(d.at("intended")), side(d.at("heard"))));
  }
  return out;
}

void add_item(const json& item, Report& report) {
  const std::int64_t t_ms = item.at("t").at("t_ms").get<std::int64_t>();
  const auto type = item.at("type").get<std::string>();
  const auto cause = item.at("cause").get<std::string>();
  if (!parse_wire<Cause>(cause)) {
    throw std::runtime_error("unknown cause " + cause);
  }
  if (type == wire_name(ItemType::kInternalConsistency)) {
    report.findings.push_back(
        {.t_ms = t_ms, .kind = item.at("evidence").at("kind").get<std::string>()});
  } else if (type == wire_name(ItemType::kSpeechFidelity) ||
             type == wire_name(ItemType::kContentSync)) {
    // off_screen is reported for the agent but is not a failure (owner decision 2026-12-02).
    if (cause == wire_name(Cause::kNone) || cause == wire_name(Cause::kOffScreen)) {
      ++report.ok_checks;
      return;
    }
    report.problems.push_back({
        .t_ms = t_ms,
        .type = line_type(type),
        .cause = cause,
        .diffs = speech_diffs(item.at("evidence").at("speech")),
    });
  } else if (type != wire_name(ItemType::kPipelineGap)) {
    throw std::runtime_error("unknown item type " + type);
  }
}

std::int64_t distance(std::int64_t t_ms, const LabeledUnit& unit) {
  return std::max({std::int64_t{0}, unit.t_start_ms - t_ms, t_ms - unit.t_end_ms});
}

std::optional<std::size_t> nearest_unit(const std::vector<LabeledUnit>& units, std::int64_t t_ms) {
  std::optional<std::size_t> best;
  std::int64_t best_distance = kWindowMs;
  for (std::size_t i = 0; i < units.size(); ++i) {
    const std::int64_t d = distance(t_ms, units.at(i));
    if (d < best_distance || (d == best_distance && !best)) {
      best = i;
      best_distance = d;
    }
  }
  return best;
}

bool is_problem(LineType type) {
  return type == LineType::speech_fidelity || type == LineType::content_sync;
}

// The problem items matched to one unit.
struct UnitHits {
  std::optional<std::size_t> same;  // nearest item of the unit's type
  bool other = false;               // an item of the other problem type
  bool any = false;
};

void add_unit(const LabeledUnit& unit, const UnitHits& hits,
              const std::vector<ProblemCheck>& problems, RunScore& score) {
  if (unit.expected == LineType::excluded) {
    ++score.excluded;
    return;
  }
  if (unit.expected == LineType::none) {
    ++score.none_units;
    score.none_flagged += hits.any ? 1 : 0;
    return;
  }
  if (!unit.detectable) {
    ++score.undetectable;
    score.undetectable_detected += hits.same ? 1 : 0;
    return;
  }
  ++score.problem_units;
  if (!hits.same) {
    score.confused += hits.other ? 1 : 0;
    return;
  }
  ++score.detected;
  const ProblemCheck& item = problems.at(*hits.same);
  score.cause_ok += std::ranges::find(unit.causes, item.cause) != unit.causes.end() ? 1 : 0;
  if (!unit.diffs.empty()) {
    const DiffScore d = score_diffs(item.diffs, unit.diffs);
    score.diffs.true_pos += d.true_pos.size();
    score.diffs.false_pos += d.false_pos.size();
    score.diffs.false_neg += d.false_neg.size();
  }
}

void score_units(const RunLabels& labels, const Report& report, RunScore& score) {
  std::vector<UnitHits> hits(labels.units.size());
  for (std::size_t k = 0; k < report.problems.size(); ++k) {
    const ProblemCheck& item = report.problems.at(k);
    assert(is_problem(item.type));
    ++score.problem_items;
    const auto i = nearest_unit(labels.units, item.t_ms);
    if (!i) {
      continue;
    }
    const LabeledUnit& unit = labels.units.at(*i);
    UnitHits& h = hits.at(*i);
    h.any = true;
    if (unit.expected == LineType::excluded) {
      ++score.items_ignored;
    } else if (unit.expected != item.type) {
      h.other = h.other || is_problem(unit.expected);
    } else {
      ++score.items_true;
      if (!h.same || distance(item.t_ms, unit) < distance(report.problems.at(*h.same).t_ms, unit)) {
        h.same = k;
      }
    }
  }
  for (std::size_t i = 0; i < labels.units.size(); ++i) {
    add_unit(labels.units.at(i), hits.at(i), report.problems, score);
  }
}

// The scene whose range holds t_ms and that started last: scenes overlap by the crossfade, and a
// finding's time is the start of the scene it was found in.
std::optional<std::size_t> owning_scene(const std::vector<LabeledScene>& scenes,
                                        std::int64_t t_ms) {
  std::optional<std::size_t> best;
  for (std::size_t i = 0; i < scenes.size(); ++i) {
    const LabeledScene& s = scenes.at(i);
    if (s.t_start_ms <= t_ms && t_ms <= s.t_end_ms &&
        (!best || s.t_start_ms > scenes.at(*best).t_start_ms)) {
      best = i;
    }
  }
  return best;
}

// Marks the first unused expected finding of `kind`; false if there is none.
bool take(const std::vector<std::string>& kinds, std::vector<bool>& used, const std::string& kind) {
  for (std::size_t j = 0; j < kinds.size(); ++j) {
    if (!used.at(j) && kinds.at(j) == kind) {
      used.at(j) = true;
      return true;
    }
  }
  return false;
}

KindScore& kind_score(RunScore& score, const std::string& kind) {
  return score.consistency.try_emplace(kind).first->second;
}

void score_findings(const RunLabels& labels, const Report& report, RunScore& score) {
  std::vector<std::vector<bool>> used;
  used.reserve(labels.scenes.size());
  for (const LabeledScene& s : labels.scenes) {
    used.emplace_back(s.finding_kinds.size(), false);
  }
  for (const Finding& f : report.findings) {
    const auto owner = owning_scene(labels.scenes, f.t_ms);
    if (owner && take(labels.scenes.at(*owner).finding_kinds, used.at(*owner), f.kind)) {
      ++kind_score(score, f.kind).true_pos;
      continue;
    }
    ++kind_score(score, f.kind).false_pos;
    score.unmatched.push_back({
        .variant = labels.variant,
        .t_ms = f.t_ms,
        .kind = f.kind,
        .shot = owner ? labels.scenes.at(*owner).shot : std::string(),
    });
  }
  for (std::size_t i = 0; i < labels.scenes.size(); ++i) {
    for (std::size_t j = 0; j < used.at(i).size(); ++j) {
      kind_score(score, labels.scenes.at(i).finding_kinds.at(j)).false_neg +=
          used.at(i).at(j) ? 0 : 1;
    }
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
  constexpr std::array<std::string_view, 6> kSets{"E0", "E1", "E2", "E3", "E4", "E5"};
  if (std::ranges::find(kSets, labels.set) == kSets.end() ||
      (labels.split != "tune" && labels.split != "eval")) {
    throw std::runtime_error("unknown set or split in " + labels.variant);
  }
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

RunScore score_run(const RunLabels& labels, const Report& report) {
  RunScore score;
  score_units(labels, report, score);
  score_findings(labels, report, score);
  return score;
}

RunScore& operator+=(RunScore& sum, const RunScore& run) {
  sum.problem_units += run.problem_units;
  sum.detected += run.detected;
  sum.confused += run.confused;
  sum.cause_ok += run.cause_ok;
  sum.undetectable += run.undetectable;
  sum.undetectable_detected += run.undetectable_detected;
  sum.excluded += run.excluded;
  sum.none_units += run.none_units;
  sum.none_flagged += run.none_flagged;
  sum.problem_items += run.problem_items;
  sum.items_true += run.items_true;
  sum.items_ignored += run.items_ignored;
  const auto add = [](KindScore& to, const KindScore& from) {
    to.true_pos += from.true_pos;
    to.false_pos += from.false_pos;
    to.false_neg += from.false_neg;
  };
  add(sum.diffs, run.diffs);
  for (const auto& [kind, k] : run.consistency) {
    add(kind_score(sum, kind), k);
  }
  sum.unmatched.insert(sum.unmatched.end(), run.unmatched.begin(), run.unmatched.end());
  return sum;
}

}  // namespace democue::dev
