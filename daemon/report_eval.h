#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace democue::dev {

// What a narration line is labeled as, or what a problem check reports (only the two issue types).
enum class LineType : std::uint8_t { none, excluded, speech_fidelity, content_sync };

// One narration line of eval/compare/labels/<variant>.json.
struct LabeledUnit {
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
  LineType expected = LineType::none;
  std::vector<std::string> causes;  // any of them is right
  std::vector<std::string> diffs;   // E3 comparison 1 differences as diff_label() writes them
  bool detectable = true;           // false: E1 line whose screen stays the same (design.md 10.2)
};

struct LabeledScene {
  std::string shot;
  std::int64_t t_start_ms = 0;
  std::int64_t t_end_ms = 0;
  std::vector<std::string> finding_kinds;  // one entry per expected finding
};

struct RunLabels {
  std::string variant;
  std::string set;    // E0..E4
  std::string split;  // tune or eval
  std::vector<LabeledUnit> units;
  std::vector<LabeledScene> scenes;
};

// An item whose type is speech_fidelity or content_sync and whose cause is not "none".
struct ProblemCheck {
  std::int64_t t_ms = 0;
  LineType type = LineType::content_sync;
  std::string cause;
  std::vector<std::string> diffs;  // speech evidence differences as diff_label() writes them
};

struct Finding {
  std::int64_t t_ms = 0;
  std::string kind;
};

// The parts of a report.json (design.md 8.8 data with 8.9 input and processing) the scores read.
struct Report {
  std::int64_t duration_ms = 0;
  std::optional<std::int64_t> dropped_total;  // only dev analyze runs have processing
  std::size_t items = 0;
  std::size_t ok_checks = 0;
  std::vector<ProblemCheck> problems;
  std::vector<Finding> findings;
};

// Both throw on malformed JSON, a missing field or an unknown enum value.
RunLabels parse_run_labels(std::string_view text);
Report parse_report(std::string_view text);

}  // namespace democue::dev
