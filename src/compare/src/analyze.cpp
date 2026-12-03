#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "consistency.h"
#include "democue/compare/align.h"
#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/shared/report_names.h"
#include "democue/speech.h"
#include "dtw.h"
#include "heard.h"
#include "intent.h"
#include "screen.h"
#include "sync.h"
#include "terms.h"

namespace democue::compare {
namespace {

// The heard material of one narration unit, before any verdict.
struct Unit {
  std::optional<SpeechCheck> speech;
  std::vector<Word> words;  // time order; empty for an unheard line
  std::int64_t t_ms = 0;
  std::optional<NotComparable> not_comparable;  // decided before comparison 2 (7.5 #1)
};

// 50 ms absorbs word timestamp error (design.md 7.2 step 5 draft).
constexpr std::int64_t kOverlapMinMs = 50;

bool fidelity_ok(const ScriptAlignment& a, const Thresholds& thresholds) {
  return a.coverage >= thresholds.coverage && a.substituted == 0;
}

std::vector<Word> words_within(std::span<const Utterance> finals, std::int64_t t0_ms,
                               std::int64_t t1_ms) {
  std::vector<Word> out;
  for (const Utterance& u : finals) {
    std::ranges::copy_if(u.words, std::back_inserter(out), [&](const Word& w) {
      return w.t_start_ms >= t0_ms && w.t_end_ms <= t1_ms;
    });
  }
  return out;
}

void claim(std::vector<Utterance>& finals, std::int64_t t0_ms, std::int64_t t1_ms) {
  for (Utterance& u : finals) {
    std::erase_if(u.words,
                  [&](const Word& w) { return w.t_start_ms >= t0_ms && w.t_end_ms <= t1_ms; });
  }
}

// Each line is aligned against all finals, not in order, so a sentence heard at another time
// (E2) is still found and its cause comes from comparison 2, not from the TTS. Words a line has
// claimed are not offered to later lines, so a line said twice is checked twice. A line under
// heard_line coverage is taken as unspoken: every word missing.
std::vector<Unit> units_from_script(std::span<const std::string> script,
                                    std::span<const Utterance> finals,
                                    const Thresholds& thresholds) {
  std::vector<Unit> units;
  std::vector<Utterance> unclaimed(finals.begin(), finals.end());
  std::int64_t previous_end = 0;
  for (std::size_t line = 0; line < script.size(); ++line) {
    const std::string& script_line = script.subspan(line).front();
    ScriptAlignment a = align_script(script_line, unclaimed, kComparisonThresholds);
    Unit unit;
    if (a.coverage < thresholds.heard_line || !a.actual_start_ms || !a.actual_end_ms) {
      a = align_script(script_line, {}, kComparisonThresholds);
      unit.t_ms = previous_end;
    } else {
      unit.words = words_within(unclaimed, *a.actual_start_ms, *a.actual_end_ms);
      unit.t_ms = *a.actual_start_ms;
      previous_end = *a.actual_end_ms;
      claim(unclaimed, *a.actual_start_ms, *a.actual_end_ms);
    }
    const bool ok = fidelity_ok(a, thresholds);
    unit.speech = SpeechCheck{
        .unit = ScriptLine{.index = line},
        .intended = script_line,
        .alignment = std::move(a),
        .ok = ok,
    };
    units.push_back(std::move(unit));
  }
  return units;
}

// The largest overlap of intent i's aligned span with another intent's, and the final that holds
// the shared stretch.
std::optional<Overlap> overlap_of(std::size_t i, const std::vector<IntentAlignment>& aligned,
                                  std::span<const Utterance> finals) {
  const ScriptAlignment& mine = aligned.at(i).alignment;
  if (!mine.actual_start_ms || !mine.actual_end_ms) {
    return std::nullopt;
  }
  std::optional<Overlap> best;
  for (std::size_t j = 0; j < aligned.size(); ++j) {
    const ScriptAlignment& other = aligned.at(j).alignment;
    if (j == i || !other.actual_start_ms || !other.actual_end_ms) {
      continue;
    }
    const std::int64_t t0 = std::max(*mine.actual_start_ms, *other.actual_start_ms);
    const std::int64_t t1 = std::min(*mine.actual_end_ms, *other.actual_end_ms);
    if (t1 - t0 < kOverlapMinMs || (best && t1 - t0 <= best->overlap_ms)) {
      continue;
    }
    const auto holder = std::ranges::find_if(finals, [&](const Utterance& u) {
      return std::ranges::any_of(
          u.words, [&](const Word& w) { return w.t_start_ms < t1 && w.t_end_ms > t0; });
    });
    assert(holder != finals.end());  // both spans are heard words
    best = Overlap{.with_utterance_id = holder->utterance_id, .overlap_ms = t1 - t0};
  }
  return best;
}

// Each intent is aligned in its own 7.2 window and claims no words, so two intents can share
// heard words; 7.2 step 5 reports that as an overlap instead of hiding one of them.
std::vector<Unit> units_from_intents(const TimedIntents& in, std::span<const Utterance> finals,
                                     const Thresholds& thresholds) {
  std::vector<IntentAlignment> aligned;
  aligned.reserve(in.intents.size());
  for (const TimedIntent& intent : in.intents) {
    aligned.push_back(align_intent(closed_at(intent, in.now_ms), finals));
  }
  std::vector<Unit> units;
  for (std::size_t i = 0; i < in.intents.size(); ++i) {
    const TimedIntent& intent = in.intents.at(i);
    const ScriptAlignment& a = aligned.at(i).alignment;
    Unit unit{
        .speech = std::nullopt,
        .words = {},
        .t_ms = a.actual_start_ms.value_or(intent.t_start_ms),
        .not_comparable = std::nullopt,
    };
    if (a.actual_start_ms && a.actual_end_ms) {
      unit.words = words_within(finals, *a.actual_start_ms, *a.actual_end_ms);
    }
    if (intent.hint == Hint::kNone) {
      unit.not_comparable = NotComparable::kIntroHint;
    }
    unit.speech = SpeechCheck{
        .unit =
            IntentTiming{
                .intent_id = intent.intent_id,
                .delay_ms = aligned.at(i).delay_ms,
                .overlap = overlap_of(i, aligned, finals),
            },
        .intended = intent.text,
        .alignment = a,
        .ok = fidelity_ok(a, thresholds),
    };
    units.push_back(std::move(unit));
  }
  return units;
}

std::vector<Unit> units_from_speech(std::span<const Utterance> finals) {
  std::vector<Unit> units;
  for (std::vector<Word>& sentence : heard_sentences(finals)) {
    const std::int64_t t = sentence.front().t_start_ms;
    units.push_back({
        .speech = std::nullopt,
        .words = std::move(sentence),
        .t_ms = t,
        .not_comparable = std::nullopt,
    });
  }
  return units;
}

std::vector<Unit> units_of(const Units& units, const Snapshot& snapshot,
                           const Thresholds& thresholds) {
  if (const auto* script = std::get_if<ScriptLines>(&units)) {
    return units_from_script(script->lines, snapshot.finals, thresholds);
  }
  if (const auto* intents = std::get_if<TimedIntents>(&units)) {
    return units_from_intents(*intents, snapshot.finals, thresholds);
  }
  return units_from_speech(snapshot.finals);
}

std::string joined(std::span<const Word> words) {
  std::string out;
  for (const Word& w : words) {
    out += out.empty() ? "" : " ";
    out += w.text;
  }
  return out;
}

// design.md 7.6 cause table without the tts(timing) row: D-8 has not set T_delay.
Cause classify(const std::optional<SpeechCheck>& speech, const ContentSync& screen,
               const Thresholds& thresholds) {
  if (speech && !speech->ok) {
    return Cause::kTts;
  }
  if (std::holds_alternative<UnreadShortfall>(screen)) {
    return Cause::kUnknown;
  }
  if (const auto* reason = std::get_if<NotComparable>(&screen)) {
    return *reason == NotComparable::kNoOcr ? Cause::kUnknown : Cause::kNone;
  }
  const auto& sync = std::get<SyncScore>(screen);
  if (sync.ok) {
    return Cause::kNone;
  }
  // The missing words are ones the session never shows: an explanation or a claim about nothing on
  // screen. Reported apart from content so the agent can tell the two (owner decision 2026-12-02).
  if (sync.off_screen) {
    return Cause::kOffScreen;
  }
  return sync.shift && sync.shift->score_at_best >= thresholds.sync ? Cause::kScreenTiming
                                                                    : Cause::kContent;
}

// Draft: below any content or timing item with a score under half of T_sync, so an explanation
// never outranks a sentence that contradicts its screen.
constexpr double kOffScreenSeverity = 0.25;

double severity(const NarrationCheck& check, const Thresholds& thresholds) {
  switch (check.cause) {
    case Cause::kNone:
      return 0;
    case Cause::kTts:
      assert(check.speech);
      return std::clamp(check.speech->alignment.wer, 0.0, 1.0);
    case Cause::kUnknown:
      return 1;
    case Cause::kOffScreen:
      return kOffScreenSeverity;
    case Cause::kScreenTiming:
    case Cause::kContent:
      break;
  }
  const double score = std::get<SyncScore>(check.screen).score;
  return std::clamp((thresholds.sync - score) / thresholds.sync, 0.0, 1.0);
}

// Distinct terms of all units, so the match table has one row per term.
std::vector<std::u32string> index_terms(std::vector<UnitTerms>& units) {
  std::map<std::u32string, std::size_t> rows;
  std::vector<std::u32string> distinct;
  for (UnitTerms& unit : units) {
    for (const Term& term : unit.terms) {
      const auto [it, added] = rows.try_emplace(term.norm, distinct.size());
      if (added) {
        distinct.push_back(term.norm);
      }
      unit.rows.push_back(it->second);
    }
  }
  return distinct;
}

// A finding is placed at the start of its scene.
std::vector<ReportItem> problem_items(const Report& report, const Screens& screens,
                                      const Thresholds& thresholds) {
  std::vector<ReportItem> items;
  for (std::size_t i = 0; i < report.findings.size(); ++i) {
    const ConsistencyFinding& finding = report.findings.at(i);
    const auto scene = std::ranges::find(screens.scenes, finding.scene_id, &Scene::scene_id);
    assert(scene != screens.scenes.end());
    items.push_back({
        .t_ms = scene->t_start_ms,
        .type = ItemType::kInternalConsistency,
        .cause = Cause::kContent,
        .severity = finding.confidence,
        .index = i,
    });
  }
  for (std::size_t i = 0; i < report.checks.size(); ++i) {
    const NarrationCheck& check = report.checks.at(i);
    if (check.cause != Cause::kNone) {
      items.push_back({
          .t_ms = check.t_ms,
          .type = check.cause == Cause::kTts ? ItemType::kSpeechFidelity : ItemType::kContentSync,
          .cause = check.cause,
          .severity = severity(check, thresholds),
          .index = i,
      });
    }
  }
  std::ranges::stable_sort(items, {}, &ReportItem::t_ms);
  return items;
}

std::vector<UnitTerms> terms_of(const std::vector<Unit>& units) {
  std::vector<UnitTerms> terms;
  terms.reserve(units.size());
  for (const Unit& unit : units) {
    terms.push_back({.terms = content_terms(unit.words), .rows = {}});
  }
  return terms;
}

}  // namespace

Report analyze(const Snapshot& snapshot, const Units& narration, const Thresholds& thresholds) {
  const Screens screens = read_screens(snapshot.scenes);
  std::vector<Unit> units = units_of(narration, snapshot, thresholds);
  std::vector<UnitTerms> terms = terms_of(units);
  const MatchTable table = build_match_table(index_terms(terms), screens, thresholds);
  Report report;
  std::vector<AlignedUnit> aligned;
  std::vector<std::size_t> aligned_check;
  for (std::size_t u = 0; u < units.size(); ++u) {
    Unit& unit = units.at(u);
    NarrationCheck check{
        .t_ms = unit.t_ms,
        .speech = std::move(unit.speech),
        .heard = std::nullopt,
        .screen = unit.not_comparable.value_or(NotComparable::kNoContentTerms),
        .dtw_offset_ms = std::nullopt,
        .cause = Cause::kNone,
    };
    if (!unit.words.empty()) {
      check.heard = Heard{
          .text = joined(unit.words),
          .t_start_ms = unit.words.front().t_start_ms,
          .t_end_ms = unit.words.back().t_end_ms,
      };
    }
    if (check.heard && !unit.not_comparable) {
      check.screen = score_unit(terms.at(u), *check.heard, table, screens, thresholds);
      if (std::holds_alternative<SyncScore>(check.screen)) {
        aligned.push_back({
            .terms = &terms.at(u),
            .t0_ms = check.heard->t_start_ms,
            .t1_ms = check.heard->t_end_ms,
        });
        aligned_check.push_back(u);
      }
    }
    check.cause = classify(check.speech, check.screen, thresholds);
    report.checks.push_back(std::move(check));
  }
  // Script lines may have been heard out of order; the scene alignment runs in heard order.
  std::vector<std::size_t> order(aligned.size());
  std::iota(order.begin(), order.end(), 0);
  std::ranges::stable_sort(order, {}, [&](std::size_t a) { return aligned.at(a).t0_ms; });
  std::vector<AlignedUnit> heard_order;
  heard_order.reserve(order.size());
  for (const std::size_t a : order) {
    heard_order.push_back(aligned.at(a));
  }
  const auto offsets = dtw_offsets(heard_order, table, screens, thresholds);
  for (std::size_t k = 0; k < offsets.size(); ++k) {
    report.checks.at(aligned_check.at(order.at(k))).dtw_offset_ms = offsets.at(k);
  }
  std::ranges::stable_sort(report.checks, {}, &NarrationCheck::t_ms);
  for (const ScreenText& screen : screens.ready) {
    std::ranges::move(check_consistency(screen, thresholds), std::back_inserter(report.findings));
  }
  report.items = problem_items(report, screens, thresholds);
  return report;
}

}  // namespace democue::compare
