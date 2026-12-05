#include "sync.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "jamo.h"
#include "pictures.h"
#include "screen.h"
#include "terms.h"

namespace democue::compare {
namespace {

bool overlaps(const Scene& scene, std::int64_t t0_ms, std::int64_t t1_ms) {
  return scene.t_start_ms <= t1_ms && scene.t_end_ms >= t0_ms;
}

// The one place that decides which screens a heard span may match (design.md 7.4): the scenes in
// the window, and the scene right after the one playing when the span starts. A demo's narration
// announces the next step before it is shown ("기어를 주행으로 바꾸고…" while still parked), which
// is not a mismatch (owner decision 2026-12-02); speaking of a scene already gone still is.
std::vector<std::size_t> visible(const Screens& screens, std::int64_t t0_ms, std::int64_t t1_ms,
                                 const Thresholds& thresholds) {
  std::vector<std::size_t> out;
  for (std::size_t i = 0; i < screens.ready.size(); ++i) {
    if (overlaps(ready_scene_of(screens, i), t0_ms - thresholds.window_ms,
                 t1_ms + thresholds.window_ms)) {
      out.push_back(i);
    }
  }
  // Scenes are in time order and each ends where the next starts: the playing one is the last
  // that has started.
  std::optional<std::size_t> playing;
  for (std::size_t k = 0; k < screens.scenes.size(); ++k) {
    if (screens.scenes.subspan(k).front().t_start_ms <= t0_ms) {
      playing = k;
    }
  }
  if (playing) {
    const auto next = std::ranges::find(screens.ready_scene, *playing + 1);
    const auto i = static_cast<std::size_t>(next - screens.ready_scene.begin());
    if (next != screens.ready_scene.end() && std::ranges::find(out, i) == out.end()) {
      out.push_back(i);
    }
  }
  return out;
}

bool is_number_char(char32_t c) { return (c >= U'0' && c <= U'9') || c == U'.'; }

// Maximal runs of digits (and decimal points) in normalized text.
std::vector<std::u32string_view> number_runs(std::u32string_view text) {
  std::vector<std::u32string_view> runs;
  for (std::size_t k = 0; k < text.size();) {
    if (!is_number_char(text.at(k))) {
      ++k;
      continue;
    }
    std::size_t end = k;
    while (end < text.size() && is_number_char(text.at(end))) {
      ++end;
    }
    runs.push_back(text.substr(k, end - k));
    k = end;
  }
  return runs;
}

// A number never matches partially: "2회" is not in "12회" and "8.7km" is not "7.8 km", although
// their jamo similarity is high. Every number of the term must be a whole number of the block.
bool numbers_agree(std::u32string_view term, std::u32string_view block) {
  const std::vector<std::u32string_view> in_block = number_runs(block);
  return std::ranges::all_of(number_runs(term), [&](std::u32string_view run) {
    return std::ranges::find(in_block, run) != in_block.end();
  });
}

Cell best_cell(std::u32string_view term, const ScreenText& screen, const Thresholds& thresholds) {
  // A picture the narration names is on screen as surely as its matching text would be.
  if (const auto cls = picture_class(term)) {
    if (const PictureScore* shown = shown_picture(screen, *cls)) {
      return {.value = 1.0F, .block = -1, .picture = shown};
    }
  }
  Cell cell;
  for (std::size_t b = 0; b < screen.ui.size(); ++b) {
    const TextBlock& block = screen.ui.at(b);
    if (!numbers_agree(term, block.norm)) {
      continue;
    }
    const double w_conf = std::min(1.0, block.confidence / thresholds.ocr_confidence);
    const auto value = static_cast<float>(w_conf * substring_similarity(term, block.norm));
    if (value > cell.value) {
      cell = {.value = value, .block = static_cast<std::int32_t>(b), .picture = nullptr};
    }
  }
  return cell;
}

struct TermBest {
  std::optional<std::size_t> screen;  // set when a screen reaches T_term
  Cell cell;
};

struct Scored {
  double score = 0;
  std::vector<TermBest> best;  // per term
};

// Each term is matched against the screens visible when it was heard, not one window for the
// whole unit (design.md 7.6): with 6 s scenes a whole-sentence window keeps the right scene in view
// for a 3 or 5 s shift. First measurement: Youden J 0.56 per term vs 0.29 per unit on the car
// tune set (docs/decisions/compare-stage5.md).
Scored score_at(const UnitTerms& unit, std::int64_t shift_ms, const MatchTable& table,
                const Screens& screens, const Thresholds& thresholds) {
  Scored out;
  double total = 0;
  for (std::size_t j = 0; j < unit.terms.size(); ++j) {
    const Term& term = unit.terms.at(j);
    TermBest best;
    for (const std::size_t i :
         visible(screens, term.t_start_ms + shift_ms, term.t_end_ms + shift_ms, thresholds)) {
      const Cell& cell = cell_at(table, unit.rows.at(j), i);
      if (cell.value >= thresholds.term_match && cell.value > best.cell.value) {
        best = {.screen = i, .cell = cell};
      }
    }
    const double w = table.weight.at(unit.rows.at(j));
    total += w;
    out.score += w * best.cell.value;
    out.best.push_back(best);
  }
  out.score = total > 0 ? out.score / total : 0;
  return out;
}

// A scene that was never OCRed (dropped, or never stable: scrolling, animation) is unchecked, not
// empty.
bool unread_in_window(const Screens& screens, std::int64_t t0_ms, std::int64_t t1_ms,
                      const Thresholds& thresholds) {
  return std::ranges::any_of(screens.scenes, [&](const Scene& s) {
    return std::holds_alternative<NoOcr>(s.ocr) &&
           overlaps(s, t0_ms - thresholds.window_ms, t1_ms + thresholds.window_ms);
  });
}

std::optional<NotComparable> not_comparable(const UnitTerms& unit, std::int64_t t0_ms,
                                            std::int64_t t1_ms, const Screens& screens,
                                            const Thresholds& thresholds) {
  if (unit.terms.empty()) {
    return NotComparable::kNoContentTerms;
  }
  for (const std::size_t i : visible(screens, t0_ms, t1_ms, thresholds)) {
    if (std::ranges::any_of(screens.ready.at(i).ui, counts_as_text)) {
      return std::nullopt;
    }
  }
  // "No screen text" needs every scene in the window read.
  return unread_in_window(screens, t0_ms, t1_ms, thresholds) ? NotComparable::kNoOcr
                                                             : NotComparable::kNoScreenText;
}

// The scene holding the most matched weight, else the scene playing at t0.
std::optional<std::int64_t> evidence_scene(const UnitTerms& unit, const Scored& scored,
                                           std::int64_t t0_ms, const MatchTable& table,
                                           const Screens& screens) {
  std::vector<double> mass(screens.ready.size(), 0);
  for (std::size_t j = 0; j < scored.best.size(); ++j) {
    if (const auto screen = scored.best.at(j).screen) {
      mass.at(*screen) += table.weight.at(unit.rows.at(j)) * scored.best.at(j).cell.value;
    }
  }
  const auto top = std::ranges::max_element(mass);
  if (top != mass.end() && *top > 0) {
    return screens.ready.at(static_cast<std::size_t>(top - mass.begin())).scene_id;
  }
  const auto playing = std::ranges::find_if(
      screens.scenes, [&](const Scene& s) { return overlaps(s, t0_ms, t0_ms); });
  if (playing == screens.scenes.end()) {
    return std::nullopt;
  }
  return playing->scene_id;
}

std::vector<TermEvidence> evidence(const UnitTerms& unit, const Scored& scored,
                                   const Screens& screens) {
  std::vector<TermEvidence> out;
  out.reserve(unit.terms.size());
  for (std::size_t j = 0; j < unit.terms.size(); ++j) {
    TermEvidence e{
        .term = to_utf8(unit.terms.at(j).norm),
        .t_ms = unit.terms.at(j).t_start_ms,
        .match = std::nullopt,
        .picture = std::nullopt,
    };
    const TermBest& best = scored.best.at(j);
    if (best.screen && best.cell.picture != nullptr) {
      e.picture = MatchedPicture{
          .scene_id = screens.ready.at(*best.screen).scene_id,
          .picture = *best.cell.picture,
      };
    } else if (best.screen) {
      const ScreenText& screen = screens.ready.at(*best.screen);
      const TextBlock& block = screen.ui.at(static_cast<std::size_t>(best.cell.block));
      e.match = MatchedBlock{
          .scene_id = screen.scene_id,
          .block = block.index,
          .ocr_text = block.text,
          .similarity = best.cell.value,
      };
    }
    out.push_back(std::move(e));
  }
  return out;
}

// Every term the window failed to match is on no read screen of the session: what is missing is
// not screen vocabulary, so the mismatch has no screen evidence (design.md 7.6 off_screen). A
// missing term that another scene shows is evidence of a misplaced or wrong sentence.
bool unmatched_are_off_screen(const UnitTerms& unit, const Scored& scored, const MatchTable& table,
                              const Thresholds& thresholds) {
  for (std::size_t j = 0; j < unit.terms.size(); ++j) {
    if (scored.best.at(j).screen) {
      continue;
    }
    for (std::size_t i = 0; i < table.screen_count; ++i) {
      if (cell_at(table, unit.rows.at(j), i).value >= thresholds.term_match) {
        return false;
      }
    }
  }
  return true;
}

// Draft: matching a title or header says more about which page the sentence is about than
// matching any other text (owner decision 2026-12-01, title/header-centred comparison).
constexpr double kTitleWeight = 3.0;

// How well the whole unit fits one screen, a title match counting kTitleWeight times.
double topic_score(const UnitTerms& unit, std::size_t screen, const MatchTable& table,
                   const Screens& screens, const Thresholds& thresholds) {
  double total = 0;
  double matched = 0;
  for (const std::size_t row : unit.rows) {
    const double w = table.weight.at(row);
    const Cell& cell = cell_at(table, row, screen);
    total += w;
    if (cell.value < thresholds.term_match) {
      continue;
    }
    const bool title = cell.block >= 0 &&
                       screens.ready.at(screen).ui.at(static_cast<std::size_t>(cell.block)).title;
    matched += w * cell.value * (title ? kTitleWeight : 1.0);
  }
  return total > 0 ? matched / total : 0;
}

// Draft: two scenes show one page when half the smaller one's texts are on the other too. A page
// comes back later in a demo, and a slide that animates or a screen that scrolls splits into
// scenes; such a scene is the page that is playing, not a page elsewhere (2026-12-03, real demos).
constexpr double kSamePageShare = 0.5;

// Draft: another page must fit the sentence this much better to count. Screens of one app share
// words and OCR misses some words on any screen, so a small lead is no evidence (2026-12-03).
constexpr double kFitMargin = 0.25;

// A single OCR character error on a repeated screen should not split one page into two.
constexpr double kSameBlockSimilarity = 0.85;

// One shared text is too little: a status line or a tab is on several pages.
bool same_page(const ScreenText& a, const ScreenText& b) {
  // A one-character text is an icon or a digit, on most screens alike.
  const auto counts = [](const TextBlock& t) { return t.norm.size() >= 2; };
  const auto on_b = [&](const TextBlock& t) {
    return counts(t) && std::ranges::any_of(b.ui, [&](const TextBlock& u) {
             return counts(u) &&
                    (u.norm == t.norm || jamo_similarity(t.norm, u.norm) >= kSameBlockSimilarity);
           });
  };
  const auto shared = std::ranges::count_if(a.ui, on_b);
  const auto smaller =
      std::min(std::ranges::count_if(a.ui, counts), std::ranges::count_if(b.ui, counts));
  return shared >= 2 &&
         static_cast<double>(shared) >= kSamePageShare * static_cast<double>(smaller);
}

// The screens the sentence may speak of at `t_ms`, with every other scene of the same page.
std::vector<std::size_t> playing_pages(const Screens& screens, std::int64_t t_ms,
                                       const Thresholds& thresholds) {
  std::vector<std::size_t> out = visible(screens, t_ms, t_ms, thresholds);
  const std::size_t playing = out.size();
  for (std::size_t j = 0; j < screens.ready.size(); ++j) {
    const bool same = std::ranges::any_of(std::span(out).first(playing), [&](std::size_t i) {
      return i == j || same_page(screens.ready.at(i), screens.ready.at(j));
    });
    if (same && std::ranges::find(out, j) == out.end()) {
      out.push_back(j);
    }
  }
  return out;
}

// Narration summarizes a page, so not every word it says is on the page (owner decision
// 2026-12-01). The sentence fits when no other page of the session fits it clearly better than
// one it may speak of now; only a better fit elsewhere is evidence of a mismatch. "Now" is the
// middle of the sentence: a sentence heard late still overlaps its own screen at its start.
bool fits_best_here(const UnitTerms& unit, std::int64_t t0_ms, std::int64_t t1_ms,
                    const MatchTable& table, const Screens& screens, const Thresholds& thresholds) {
  const std::int64_t mid_ms = t0_ms + ((t1_ms - t0_ms) / 2);
  double here = 0;
  double here_raw = 0;
  for (const std::size_t i : playing_pages(screens, mid_ms, thresholds)) {
    here = std::max(here, topic_score(unit, i, table, screens, thresholds));
    here_raw = std::max(here_raw, screen_score(unit, i, table, thresholds));
  }
  double elsewhere = 0;
  double elsewhere_raw = 0;
  for (std::size_t i = 0; i < table.screen_count; ++i) {
    elsewhere = std::max(elsewhere, topic_score(unit, i, table, screens, thresholds));
    elsewhere_raw = std::max(elsewhere_raw, screen_score(unit, i, table, thresholds));
  }
  // A title weight elsewhere should not overturn a screen that already matches every term as well
  // as (or better than) any other screen in the session.
  if (here_raw >= thresholds.sync && here_raw >= elsewhere_raw) {
    return true;
  }
  return here > 0 && here * (1 + kFitMargin) >= elsewhere;
}

// Minimum share of heard content terms that must match the on-screen subtitle for subtitle-TTS
// sync to support an in-scene visual action when UI text alone does not cover the narration.
constexpr double kSubtitleSyncRatio = 0.6;

bool subtitle_matches_term(std::u32string_view term, std::span<const TextBlock> subtitles,
                           const Thresholds& thresholds) {
  return std::ranges::any_of(subtitles, [&](const TextBlock& sub) {
    if (!numbers_agree(term, sub.norm)) {
      return false;
    }
    const double w_conf = std::min(1.0, sub.confidence / thresholds.ocr_confidence);
    return w_conf * substring_similarity(term, sub.norm) >= thresholds.term_match;
  });
}

// Share of heard content terms matched by subtitle blocks on screens overlapping [t0_ms, t1_ms].
// Unlike visible(), this does not look ahead to the next scene, because subtitles belong to the
// screen currently playing.
double subtitle_match_ratio(const UnitTerms& unit, const Screens& screens, std::int64_t t0_ms,
                            std::int64_t t1_ms, const Thresholds& thresholds) {
  if (unit.terms.empty()) {
    return 0;
  }
  std::vector<std::size_t> playing;
  for (std::size_t i = 0; i < screens.ready.size(); ++i) {
    if (overlaps(ready_scene_of(screens, i), t0_ms, t1_ms)) {
      playing.push_back(i);
    }
  }
  const auto matched = std::ranges::count_if(unit.terms, [&](const Term& term) {
    return std::ranges::any_of(playing, [&](std::size_t i) {
      return subtitle_matches_term(term.norm, screens.ready.at(i).subtitles, thresholds);
    });
  });
  return static_cast<double>(matched) / static_cast<double>(unit.terms.size());
}

// True when non-subtitle visual motion occurred during the utterance window.
bool has_visual_action(const Screens& screens, std::int64_t t0_ms, std::int64_t t1_ms,
                       const Thresholds& thresholds) {
  const std::int64_t lo = t0_ms - thresholds.window_ms;
  const std::int64_t hi = t1_ms + thresholds.window_ms;
  for (const Scene& scene : screens.scenes) {
    for (const VisualMotion& m : scene.motions) {
      if (m.t_start_ms <= hi && m.t_end_ms >= lo) {
        return true;
      }
    }
  }
  return false;
}

ShiftProbe probe(const UnitTerms& unit, const MatchTable& table, const Screens& screens,
                 const Thresholds& thresholds) {
  ShiftProbe best;
  for (const std::int64_t shift : kShiftProbeMs) {
    const double score = score_at(unit, shift, table, screens, thresholds).score;
    const bool closer =
        score == best.score_at_best && std::abs(shift) < std::abs(best.best_shift_ms);
    if (score > best.score_at_best || closer) {
      best = {.best_shift_ms = shift, .score_at_best = score};
    }
  }
  return best;
}

}  // namespace

const Scene& ready_scene_of(const Screens& screens, std::size_t k) {
  return screens.scenes.subspan(screens.ready_scene.at(k)).front();
}

const Cell& cell_at(const MatchTable& table, std::size_t term, std::size_t screen) {
  return table.cells.at((term * table.screen_count) + screen);
}

Screens read_screens(std::span<const Scene> scenes) {
  Screens out{.scenes = scenes, .ready = {}, .ready_scene = {}};
  for (std::size_t k = 0; k < scenes.size(); ++k) {
    const Scene& scene = scenes.subspan(k).front();
    if (const auto* ocr = std::get_if<OcrResult>(&scene.ocr)) {
      out.ready.push_back(read_screen(scene.scene_id, *ocr));
      out.ready_scene.push_back(k);
    }
  }
  return out;
}

MatchTable build_match_table(std::span<const std::u32string> terms, const Screens& screens,
                             const Thresholds& thresholds) {
  MatchTable table{.screen_count = screens.ready.size(), .cells = {}, .weight = {}};
  table.cells.resize(terms.size() * table.screen_count);
  for (std::size_t t = 0; t < terms.size(); ++t) {
    int shown = 0;
    for (std::size_t i = 0; i < table.screen_count; ++i) {
      const Cell cell = best_cell(terms.subspan(t).front(), screens.ready.at(i), thresholds);
      table.cells.at((t * table.screen_count) + i) = cell;
      shown += cell.value >= thresholds.term_match ? 1 : 0;
    }
    const auto n = static_cast<double>(table.screen_count);
    table.weight.push_back(shown == 0 ? 1.0 : 1.0 + std::log((n + 1) / (shown + 1)));
  }
  return table;
}

ContentSync score_unit(const UnitTerms& unit, const Heard& heard, const MatchTable& table,
                       const Screens& screens, const Thresholds& thresholds) {
  const std::int64_t t0_ms = heard.t_start_ms;
  const std::int64_t t1_ms = heard.t_end_ms;
  if (const auto reason = not_comparable(unit, t0_ms, t1_ms, screens, thresholds)) {
    return *reason;
  }
  const Scored scored = score_at(unit, 0, table, screens, thresholds);
  // The words of a sentence pooled over every screen in its window say how much of it is on
  // screen, not which page it fits, so they decide only while an unread scene keeps the page test
  // from running (owner decision 2026-12-01: never judge by the share of words on screen).
  const bool all_read = !unread_in_window(screens, t0_ms, t1_ms, thresholds);
  bool ok = all_read ? fits_best_here(unit, t0_ms, t1_ms, table, screens, thresholds)
                     : scored.score >= thresholds.sync;
  // When UI text does not describe an on-screen action (character motion, code edit), accept the
  // utterance if the on-screen subtitle matches the heard narration AND non-subtitle visual motion
  // actually occurred in the content area during the utterance window.
  if (!ok && all_read && has_visual_action(screens, t0_ms, t1_ms, thresholds) &&
      subtitle_match_ratio(unit, screens, t0_ms, t1_ms, thresholds) >= kSubtitleSyncRatio) {
    ok = true;
  }
  SyncScore out{
      .score = scored.score,
      .ok = ok,
      .scene_id = evidence_scene(unit, scored, t0_ms, table, screens),
      .terms = evidence(unit, scored, screens),
      .shift = std::nullopt,
      .off_screen = unmatched_are_off_screen(unit, scored, table, thresholds),
  };
  // The unread scene may show what was said: a failed match there is neither content nor timing
  // (design.md 7.6 "판정 근거 부족" -> unknown). A match on the read scenes still passes.
  if (!out.ok && !all_read) {
    return UnreadShortfall{.read = std::move(out)};
  }
  if (!out.ok) {
    out.shift = probe(unit, table, screens, thresholds);
  }
  return out;
}

double screen_score(const UnitTerms& unit, std::size_t screen, const MatchTable& table,
                    const Thresholds& thresholds) {
  double total = 0;
  double matched = 0;
  for (const std::size_t row : unit.rows) {
    const double w = table.weight.at(row);
    const float value = cell_at(table, row, screen).value;
    total += w;
    matched += value >= thresholds.term_match ? w * value : 0;
  }
  return total > 0 ? matched / total : 0;
}

}  // namespace democue::compare
