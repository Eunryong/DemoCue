#include "consistency.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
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
#include "hangul.h"
#include "jamo.h"
#include "lists.h"
#include "screen.h"

namespace democue::compare {
namespace {

// A state block may hold one more char than the state: a bullet or an icon read as a letter. Two
// would read the label "도착 예정" as the state 도착. The extra char is never a syllable: "도착지"
// is a word, not the state 도착.
constexpr std::size_t kStateSlack = 1;
// Short labels one syllable apart are other words (급가속, 급감속, 급제동 side by side in a driving
// app), yet one jamo apart is within T_term for them: up to 3 chars only the exact text matches.
constexpr std::size_t kExactLabelChars = 3;
constexpr double kTruncatedFactor = 0.5;    // design.md 7.8 step 3
constexpr char32_t kApproximately = U'약';  // "약 28분" is an estimate; estimates never contradict
// "·" and "|" join separate facts on one line ("서울숲 가는 길·남은 거리 8.7 km").
constexpr std::string_view kMiddleDot = "·";

struct Unit {
  std::u32string_view norm;  // as normalize() writes it after a number
  bool counts;               // a count of things a list can show, not a measure
};

constexpr auto kUnits = std::to_array<Unit>({
    {.norm = U"회", .counts = true},
    {.norm = U"건", .counts = true},
    {.norm = U"개", .counts = true},
    {.norm = U"곳", .counts = true},
    {.norm = U"명", .counts = true},
    {.norm = U"가지", .counts = true},
    {.norm = U"킬로미터", .counts = false},
    {.norm = U"퍼센트", .counts = false},
    {.norm = U"시간", .counts = false},
    {.norm = U"원", .counts = false},
    {.norm = U"분", .counts = false},
    {.norm = U"초", .counts = false},
    {.norm = U"점", .counts = false},
    {.norm = U"m", .counts = false},
});

// design.md 7.8 names 정차 중, 주행 중 and 도착. A trip is ahead, under way or over; a car moves,
// stops or is parked. 도착 with 주차 완료 is consistent (car E4 shot 05). On/off and
// online/offline are left out: screens show them per setting and per person.
constexpr auto kTripStates = std::to_array<std::u32string_view>({U"출발전", U"주행중", U"도착"});
constexpr auto kMotionStates =
    std::to_array<std::u32string_view>({U"주행중", U"정차중", U"주차중", U"주차완료"});
constexpr auto kExclusiveGroups =
    std::to_array<std::span<const std::u32string_view>>({kTripStates, kMotionStates});

struct Quantity {
  std::u32string label;
  const Unit* unit = nullptr;
  double value = 0;
  std::vector<std::size_t> blocks;  // positions in ScreenText::ui
};

struct Context {
  const ScreenText* screen = nullptr;
  double term_match = 0;
  std::vector<Quantity> quantities;
  std::vector<List> lists;
  std::vector<bool> in_item;  // per ui block: part of a list item
};

bool is_ascii_digit(char c) { return c >= '0' && c <= '9'; }
bool is_digit(char32_t c) { return c >= U'0' && c <= U'9'; }

std::vector<std::string> segments(std::string_view text) {
  std::vector<std::string> out(1);
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text.at(i);
    const bool grouping_comma = c == ',' && i > 0 && i + 1 < text.size() &&
                                is_ascii_digit(text.at(i - 1)) && is_ascii_digit(text.at(i + 1));
    if (text.substr(i).starts_with(kMiddleDot)) {
      out.emplace_back();
      i += kMiddleDot.size() - 1;
    } else if ((c == ',' && !grouping_comma) || c == '|' || c == '/') {
      out.emplace_back();
    } else {
      out.back() += c;
    }
  }
  return out;
}

// <label><number><unit> over normalized chars, the unit ending the text: a number inside a
// sentence ("10분만 쉬어 갈까요") is not a quantity. The label may be empty.
std::optional<Quantity> read_quantity(std::u32string_view norm) {
  const auto* unit =
      std::ranges::find_if(kUnits, [&](const Unit& u) { return norm.ends_with(u.norm); });
  if (unit == kUnits.end()) {
    return std::nullopt;
  }
  const std::u32string_view rest = norm.substr(0, norm.size() - unit->norm.size());
  std::size_t start = rest.size();
  while (start > 0 && (is_digit(rest.at(start - 1)) || rest.at(start - 1) == U'.')) {
    --start;
  }
  if (start == rest.size() || !is_digit(rest.at(start))) {
    return std::nullopt;
  }
  std::string number;
  for (const char32_t c : rest.substr(start)) {
    number += static_cast<char>(c);
  }
  return Quantity{
      .label = std::u32string(rest.substr(0, start)),
      .unit = unit,
      .value = std::strtod(number.c_str(), nullptr),
      .blocks = {},
  };
}

// A label is words: digits in it mean a compound value ("1시간 8분").
bool usable_label(std::u32string& label) {
  if (label.ends_with(kApproximately)) {
    label.pop_back();
  }
  return !label.empty() && std::ranges::none_of(label, is_digit);
}

// The nearest block left of `at` on its row, when it is a label without a number ("급가감속" left
// of "0회", car shot 04).
std::optional<std::size_t> label_left_of(const ScreenText& screen, std::size_t at) {
  const Box& box = screen.ui.at(at).box;
  std::optional<std::size_t> nearest;
  for (std::size_t k = 0; k < screen.ui.size(); ++k) {
    const Box& other = screen.ui.at(k).box;
    if (other.x + other.w <= box.x && same_row(box, other) &&
        (!nearest || other.x > screen.ui.at(*nearest).box.x)) {
      nearest = k;
    }
  }
  if (!nearest) {
    return std::nullopt;
  }
  const TextBlock& label = screen.ui.at(*nearest);
  const bool words_only = counts_as_text(label) && std::ranges::none_of(label.norm, is_digit);
  return words_only ? nearest : std::nullopt;
}

std::vector<Quantity> find_quantities(const ScreenText& screen) {
  std::vector<Quantity> out;
  for (std::size_t i = 0; i < screen.ui.size(); ++i) {
    std::optional<Quantity> whole = read_quantity(screen.ui.at(i).norm);
    if (whole && whole->label.empty()) {
      if (const std::optional<std::size_t> label = label_left_of(screen, i)) {
        whole->label = screen.ui.at(*label).norm;
        whole->blocks = {*label, i};
        out.push_back(std::move(*whole));
      }
      continue;
    }
    for (const std::string& part : segments(screen.ui.at(i).text)) {
      std::optional<Quantity> q = read_quantity(normalize(split_words(part)).chars);
      if (q && usable_label(q->label)) {
        q->blocks = {i};
        out.push_back(std::move(*q));
      }
    }
  }
  return out;
}

// `label` appears in `text`.
bool names(const Context& c, std::u32string_view label, std::u32string_view text) {
  if (label.size() <= kExactLabelChars) {
    return text.find(label) != std::u32string_view::npos;
  }
  return substring_similarity(label, text) >= c.term_match;
}

bool same_words(const Context& c, std::u32string_view a, std::u32string_view b) {
  if (std::min(a.size(), b.size()) <= kExactLabelChars) {
    return a == b;
  }
  return jamo_similarity(a, b) >= c.term_match;
}

bool is_item(const Context& c, const Quantity& q) {
  return std::ranges::any_of(q.blocks, [&](std::size_t k) { return c.in_item.at(k); });
}

// The value is OCR digits read by strtod, of any length ("총 99999999999건"): only a whole number
// an int holds is a count.
bool is_summary_count(const Context& c, const Quantity& q) {
  return q.unit->counts && !is_item(c, q) && q.value == std::floor(q.value) &&
         q.value <= std::numeric_limits<int>::max();
}

ConsistencyFinding make_finding(const Context& c,
                                std::variant<CountMismatch, ExclusiveStates, ValueMismatch> what,
                                const std::vector<std::size_t>& blocks, double factor = 1) {
  ConsistencyFinding f{
      .scene_id = c.screen->scene_id,
      .what = std::move(what),
      .evidence = {},
      .confidence = 1,
  };
  for (const std::size_t k : blocks) {
    const TextBlock& b = c.screen->ui.at(k);
    f.evidence.push_back({.block = b.index, .text = b.text});
    f.confidence = std::min(f.confidence, static_cast<double>(b.confidence));
  }
  f.confidence *= factor;
  return f;
}

// Per item that names the label, the block naming it.
std::vector<std::size_t> matching_items(const Context& c, const List& list,
                                        std::u32string_view label) {
  std::vector<std::size_t> out;
  for (const std::vector<std::size_t>& item : list.items) {
    const auto hit = std::ranges::find_if(
        item, [&](std::size_t k) { return names(c, label, c.screen->ui.at(k).norm); });
    if (hit != item.end()) {
      out.push_back(*hit);
    }
  }
  return out;
}

// A list naming none of a summary's events is still its event list when it names the event of
// another summary on the screen ("급제동 1회" beside "급가속 2회", design.md 1.1). Otherwise
// the list is unrelated and an empty match says nothing.
bool lists_other_summary(const Context& c, const List& list, const Quantity& q) {
  return std::ranges::any_of(c.quantities, [&](const Quantity& other) {
    return is_summary_count(c, other) && !same_words(c, other.label, q.label) &&
           !matching_items(c, list, other.label).empty();
  });
}

void check_count(const Context& c, const Quantity& q, std::vector<ConsistencyFinding>& out) {
  const auto summary = static_cast<int>(q.value);
  const List* best = nullptr;
  std::vector<std::size_t> best_items;
  for (const List& list : c.lists) {
    std::vector<std::size_t> items = matching_items(c, list, q.label);
    if (std::cmp_equal(items.size(), summary)) {
      return;
    }
    if (best == nullptr || items.size() > best_items.size()) {
      best = &list;
      best_items = std::move(items);
    }
  }
  const auto listed = static_cast<int>(best_items.size());
  if (listed == 0) {
    const auto related = std::ranges::find_if(
        c.lists, [&](const List& list) { return lists_other_summary(c, list, q); });
    if (related == c.lists.end()) {
      return;
    }
    best = &*related;
    for (const std::vector<std::size_t>& item : best->items) {
      best_items.push_back(item.front());
    }
  }
  std::vector<std::size_t> blocks = q.blocks;
  blocks.insert(blocks.end(), best_items.begin(), best_items.end());
  out.push_back(make_finding(c,
                             CountMismatch{
                                 .label = to_utf8(q.label),
                                 .summary_count = summary,
                                 .list_items = listed,
                                 .list_truncated = best->truncated,
                             },
                             blocks, best->truncated ? kTruncatedFactor : 1));
}

bool same_label(const Context& c, const Quantity& a, const Quantity& b) {
  return a.unit == b.unit && same_words(c, a.label, b.label);
}

bool above(const Context& c, const Quantity& a, const Quantity& b) {
  const Box& p = c.screen->ui.at(a.blocks.front()).box;
  const Box& q = c.screen->ui.at(b.blocks.front()).box;
  return std::pair(p.y, p.x) < std::pair(q.y, q.x);
}

// One label with two values in two places. A label seen three or more times is a column of a
// table, one value per row, so it stays silent.
void check_values(const Context& c, std::vector<ConsistencyFinding>& out) {
  const std::size_t n = c.quantities.size();
  std::vector<std::vector<std::size_t>> peers(n);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      if (i != j && same_label(c, c.quantities.at(i), c.quantities.at(j))) {
        peers.at(i).push_back(j);
      }
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    if (peers.at(i).size() != 1 || peers.at(i).front() < i) {
      continue;
    }
    const Quantity* a = &c.quantities.at(i);
    const Quantity* b = &c.quantities.at(peers.at(i).front());
    if (is_item(c, *a) || is_item(c, *b) || a->value == b->value) {
      continue;
    }
    if (above(c, *b, *a)) {
      std::swap(a, b);
    }
    std::vector<std::size_t> blocks = a->blocks;
    blocks.insert(blocks.end(), b->blocks.begin(), b->blocks.end());
    out.push_back(make_finding(c,
                               ValueMismatch{
                                   .label = to_utf8(a->label),
                                   .unit = to_utf8(a->unit->norm),
                                   .first = a->value,
                                   .second = b->value,
                               },
                               blocks));
  }
}

// The state a whole block shows, never a state inside a sentence.
std::optional<std::u32string_view> state_of(const Context& c, const TextBlock& block,
                                            std::span<const std::u32string_view> group) {
  std::optional<std::u32string_view> best;
  double best_similarity = c.term_match;
  for (const std::u32string_view state : group) {
    const double similarity = substring_similarity(state, block.norm);
    const bool whole =
        block.norm.size() <= state.size() + kStateSlack &&
        std::cmp_less_equal(std::ranges::count_if(block.norm, is_syllable), state.size());
    if (whole && similarity >= best_similarity) {
      best = state;
      best_similarity = similarity;
    }
  }
  return best;
}

// Two states of one exclusive group outside list rows; a state in a row describes that row.
void check_states(const Context& c, std::vector<ConsistencyFinding>& out) {
  for (const std::span<const std::u32string_view> group : kExclusiveGroups) {
    std::optional<std::pair<std::u32string_view, std::size_t>> first;
    for (std::size_t k = 0; k < c.screen->ui.size(); ++k) {
      const std::optional<std::u32string_view> state =
          c.in_item.at(k) ? std::nullopt : state_of(c, c.screen->ui.at(k), group);
      if (!state || (first && first->first == *state)) {
        continue;
      }
      if (!first) {
        first.emplace(*state, k);
        continue;
      }
      out.push_back(make_finding(
          c, ExclusiveStates{.first = to_utf8(first->first), .second = to_utf8(*state)},
          {first->second, k}));
      break;
    }
  }
}

}  // namespace

std::vector<ConsistencyFinding> check_consistency(const ScreenText& screen,
                                                  const Thresholds& thresholds) {
  Context c{
      .screen = &screen,
      .term_match = thresholds.term_match,
      .quantities = find_quantities(screen),
      .lists = find_lists(screen),
      .in_item = std::vector<bool>(screen.ui.size(), false),
  };
  for (const List& list : c.lists) {
    for (const std::vector<std::size_t>& item : list.items) {
      for (const std::size_t k : item) {
        c.in_item.at(k) = true;
      }
    }
  }
  std::vector<ConsistencyFinding> out;
  for (const Quantity& q : c.quantities) {
    if (thresholds.count_mismatch && is_summary_count(c, q)) {
      check_count(c, q, out);
    }
  }
  check_values(c, out);
  check_states(c, out);
  return out;
}

}  // namespace democue::compare
