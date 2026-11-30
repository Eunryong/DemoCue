#include "dev_eval.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <ios>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "report_eval.h"

namespace democue::dev {

namespace {

namespace fs = std::filesystem;

constexpr double kMsPerMinute = 60000;
constexpr int kRatioDigits = 3;

struct EvalRun {
  RunLabels labels;
  Report report;
  RunScore score;
};

std::string read_text(const fs::path& file) {
  const std::ifstream in(file);
  if (!in) {
    throw std::runtime_error("cannot read " + file.string());
  }
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

std::vector<EvalRun> read_runs(const fs::path& list) {
  std::istringstream in(read_text(list));
  std::vector<EvalRun> runs;
  for (std::string line; std::getline(in, line);) {
    if (line.empty() || line.starts_with('#')) {
      continue;
    }
    const std::size_t tab = line.find('\t');
    if (tab == std::string::npos || line.find('\t', tab + 1) != std::string::npos) {
      throw std::runtime_error(list.string() + ": want <labels.json>\\t<report.json>: " + line);
    }
    EvalRun& run = runs.emplace_back();
    run.labels = parse_run_labels(read_text(line.substr(0, tab)));
    run.report = parse_report(read_text(line.substr(tab + 1)));
    run.score = score_run(run.labels, run.report);
  }
  return runs;
}

// Print order; a run belongs to its set, its E1 shift, its split and "all".
constexpr std::array<std::string_view, 14> kGroups{
    "E0",      "E1", "E1 +3s", "E1 +5s", "E1 +10s", "E1 -3s", "E1 -5s",
    "E1 -10s", "E2", "E3",     "E4",     "tune",    "eval",   "all",
};

// The E1 shift is the variant suffix: "..._p3" is +3 s, "..._m10" is -10 s.
std::vector<std::string> groups_of(const RunLabels& labels) {
  std::vector<std::string> out{labels.set, labels.split, "all"};
  const std::string_view v = labels.variant;
  const std::string_view last = v.substr(v.rfind('_') + 1);
  if (labels.set == "E1" && last.size() >= 2 && (last.front() == 'p' || last.front() == 'm')) {
    out.push_back("E1 " + std::string(last.front() == 'p' ? "+" : "-") +
                  std::string(last.substr(1)) + "s");
  }
  return out;
}

// Fixed digits, or "-" when nothing was counted.
std::string ratio(std::size_t num, std::size_t den) {
  if (den == 0) {
    return "-";
  }
  std::ostringstream out;
  out << std::fixed << std::setprecision(kRatioDigits)
      << static_cast<double>(num) / static_cast<double>(den);
  return out.str();
}

void print_runs(const std::vector<EvalRun>& runs) {
  std::cout << "# runs\nvariant\tset\tsplit\tduration_ms\tdropped_total\titems\tok_checks\t"
               "speech_fidelity\tcontent_sync\tinternal_consistency\n";
  for (const EvalRun& r : runs) {
    const auto count = [&](LineType type) {
      return std::ranges::count(r.report.problems, type, &ProblemCheck::type);
    };
    std::cout << r.labels.variant << '\t' << r.labels.set << '\t' << r.labels.split << '\t'
              << r.report.duration_ms << '\t'
              << (r.report.dropped_total ? std::to_string(*r.report.dropped_total) : "-") << '\t'
              << r.report.items << '\t' << r.report.ok_checks << '\t'
              << count(LineType::speech_fidelity) << '\t' << count(LineType::content_sync) << '\t'
              << r.report.findings.size() << '\n';
  }
}

struct GroupSum {
  std::string name;
  std::size_t runs = 0;
  std::int64_t duration_ms = 0;
  RunScore score;
};

std::vector<GroupSum> sum_groups(const std::vector<EvalRun>& runs) {
  std::vector<GroupSum> out;
  for (const std::string_view name : kGroups) {
    GroupSum sum{.name = std::string(name), .runs = 0, .duration_ms = 0, .score = {}};
    for (const EvalRun& r : runs) {
      const std::vector<std::string> member_of = groups_of(r.labels);
      if (std::ranges::find(member_of, name) == member_of.end()) {
        continue;
      }
      ++sum.runs;
      sum.duration_ms += r.report.duration_ms;
      sum.score += r.score;
    }
    if (sum.runs > 0) {
      out.push_back(std::move(sum));
    }
  }
  return out;
}

void print_lines(const GroupSum& g) {
  const RunScore& s = g.score;
  std::cout << g.name << '\t' << g.runs << '\t' << s.problem_units << '\t' << s.detected << '\t'
            << ratio(s.detected, s.problem_units) << '\t' << s.confused << '\t' << s.undetectable
            << '\t' << s.undetectable_detected << '\t' << s.excluded << '\t' << s.none_units << '\t'
            << s.none_flagged << '\t' << ratio(s.none_flagged, s.none_units) << '\n';
}

void print_items(const GroupSum& g) {
  const RunScore& s = g.score;
  const double minutes = static_cast<double>(g.duration_ms) / kMsPerMinute;
  std::cout << g.name << '\t' << s.problem_items << '\t' << s.items_true << '\t' << s.items_ignored
            << '\t' << ratio(s.items_true, s.problem_items - s.items_ignored) << '\t' << s.cause_ok
            << '\t' << ratio(s.cause_ok, s.detected) << '\t' << std::fixed
            << std::setprecision(kRatioDigits) << static_cast<double>(s.problem_items) / minutes
            << '\n';
}

void print_kind(const std::string& name, const std::string& kind, const KindScore& k) {
  std::cout << name << '\t' << kind << '\t' << k.true_pos << '\t' << k.false_pos << '\t'
            << k.false_neg << '\t' << ratio(k.true_pos, k.true_pos + k.false_pos) << '\t'
            << ratio(k.true_pos, k.true_pos + k.false_neg) << '\n';
}

constexpr std::string_view kKindHeader =
    "group\tkind\ttrue\tfalse_pos\tfalse_neg\tprecision\trecall\n";

}  // namespace

void run_dev_eval(const fs::path& runs) {
  const std::vector<EvalRun> scored = read_runs(runs);
  print_runs(scored);
  const std::vector<GroupSum> sums = sum_groups(scored);
  std::cout << "# lines: a problem item matches the nearest line within ±1 s\n"
               "group\truns\tproblem\tdetected\trecall\tconfused\tundetectable\t"
               "undetectable_detected\texcluded\tnone\tnone_flagged\tfp_rate\n";
  std::ranges::for_each(sums, print_lines);
  std::cout << "# items\ngroup\tproblem_items\ttrue\tignored\tprecision\tcause_ok\t"
               "cause_accuracy\tper_min\n";
  std::ranges::for_each(sums, print_items);
  std::cout << "# word diffs of detected lines with expected diffs\n" << kKindHeader;
  for (const GroupSum& g : sums) {
    const KindScore& d = g.score.diffs;
    if (d.true_pos + d.false_pos + d.false_neg > 0) {
      print_kind(g.name, "word", d);
    }
  }
  std::cout << "# consistency findings\n" << kKindHeader;
  for (const GroupSum& g : sums) {
    for (const auto& [kind, k] : g.score.consistency) {
      print_kind(g.name, kind, k);
    }
  }
  std::cout << "# unmatched findings\nvariant\tt_ms\tkind\tshot\n";
  for (const EvalRun& r : scored) {
    for (const UnmatchedFinding& u : r.score.unmatched) {
      std::cout << u.variant << '\t' << u.t_ms << '\t' << u.kind << '\t'
                << (u.shot.empty() ? "-" : u.shot) << '\n';
    }
  }
}

}  // namespace democue::dev
