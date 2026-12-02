#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "screen.h"
#include "terms.h"

namespace democue::compare {

// The session's screens: every scene and the text of the ready ones, both in time order.
struct Screens {
  std::span<const Scene> scenes;
  std::vector<ScreenText> ready;         // read_screen of each scene with an OcrResult
  std::vector<std::size_t> ready_scene;  // ready[i] is scenes[ready_scene[i]]
};

Screens read_screens(std::span<const Scene> scenes);

// The scene behind ready[k].
const Scene& ready_scene_of(const Screens& screens, std::size_t k);

struct Cell {
  float value = 0;          // max over the screen's UI blocks of w_conf x substring similarity
  std::int32_t block = -1;  // index into ScreenText::ui of that block
  // Set instead of block when the term names a picture class the screen shows; value is then 1.
  const PictureScore* picture = nullptr;
};

// match[term][screen] for the session's distinct terms against its ready screens, and each
// term's weight. Every comparison 2 question (window score, shift probe, DTW cost) is a lookup.
struct MatchTable {
  std::size_t screen_count = 0;
  std::vector<Cell> cells;     // row-major: cells[term * screen_count + screen]
  std::vector<double> weight;  // per term, see build_match_table
};

const Cell& cell_at(const MatchTable& table, std::size_t term, std::size_t screen);

// weight(t) = 1 + ln((N + 1) / (n_t + 1)), N ready screens, n_t screens showing t (7.6 IDF,
// smoothed so a term on every screen keeps a weight). A term no screen of the session shows
// weighs 1, like a menu word: it is most likely not screen vocabulary at all, and design.md 7.6's
// highest weight would let such words drag every score down.
MatchTable build_match_table(std::span<const std::u32string> terms, const Screens& screens,
                             const Thresholds& thresholds);

// A unit's terms with their rows in the table.
struct UnitTerms {
  std::vector<Term> terms;
  std::vector<std::size_t> rows;
};

// Comparison 2 of one heard unit (design.md 7.5, 7.6), with the shift probe when the score fails.
ContentSync score_unit(const UnitTerms& unit, const Heard& heard, const MatchTable& table,
                       const Screens& screens, const Thresholds& thresholds);

// The unit's score against one screen alone, without a window: the DTW cost (7.7).
double screen_score(const UnitTerms& unit, std::size_t screen, const MatchTable& table,
                    const Thresholds& thresholds);

}  // namespace democue::compare
