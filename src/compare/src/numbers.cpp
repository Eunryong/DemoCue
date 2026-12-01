#include "numbers.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The goal is that script and transcript meet, not linguistics: the same rules run on both sides,
// so an ambiguous reading ("이분" as 2분) changes both alike. Rules and evidence: design.md 7.1,
// D-7.
namespace democue::compare {
namespace {

// Larger values stay as text; nothing in a narration needs them and it keeps uint64 safe.
constexpr std::uint64_t kMaxValue = 1'000'000'000'000;
constexpr std::uint64_t kDecimal = 10;

enum class Reading : std::uint8_t { kArabic, kSino, kNative };

struct Counter {
  std::u32string_view surface;
  Reading takes;  // which spoken numeral form the counter goes with; Arabic digits take any
  std::u32string_view canonical;
  bool own_word = false;  // counts only when it starts the next word
};

// D-7 counter table for stage 4: the counters in the eval scripts plus 개 and 명, the most common
// ones. 번 becomes 회 because TTS reads "2회" as "두 번". A Sino numeral before 번 reads a number
// ("일 번 버튼" for "1번 버튼"), but only before a separate 번: "이번" is "this time". 시간
// precedes 시 (longest match first).
constexpr auto kCounters = std::to_array<Counter>({
    {.surface = U"번", .takes = Reading::kNative, .canonical = U"회"},
    {.surface = U"번", .takes = Reading::kSino, .canonical = U"회", .own_word = true},
    {.surface = U"회", .takes = Reading::kSino, .canonical = U"회"},
    {.surface = U"시간", .takes = Reading::kNative, .canonical = U"시간"},
    {.surface = U"시", .takes = Reading::kNative, .canonical = U"시"},
    {.surface = U"분", .takes = Reading::kSino, .canonical = U"분"},
    {.surface = U"원", .takes = Reading::kSino, .canonical = U"원"},
    {.surface = U"개", .takes = Reading::kNative, .canonical = U"개"},
    {.surface = U"명", .takes = Reading::kNative, .canonical = U"명"},
    {.surface = U"퍼센트", .takes = Reading::kSino, .canonical = U"퍼센트"},
    {.surface = U"킬로미터", .takes = Reading::kSino, .canonical = U"킬로미터"},
    {.surface = U"km", .takes = Reading::kSino, .canonical = U"킬로미터"},
});

struct NumeralWord {
  std::u32string_view text;
  std::uint64_t value;
};

constexpr std::u32string_view kSinoDigits = U"영일이삼사오육칠팔구";  // index is the value
constexpr std::u32string_view kSmallUnits = U"십백천";
constexpr auto kSmallUnitValues = std::to_array<std::uint64_t>({10, 100, 1000});
constexpr std::u32string_view kBigUnits = U"만억";
constexpr auto kBigUnitValues = std::to_array<std::uint64_t>({10'000, 100'000'000});
// Prefixed forms first so the longest match wins ("하나" before "한").
constexpr auto kNativeUnits = std::to_array<NumeralWord>({
    {.text = U"하나", .value = 1},
    {.text = U"한", .value = 1},
    {.text = U"둘", .value = 2},
    {.text = U"두", .value = 2},
    {.text = U"셋", .value = 3},
    {.text = U"세", .value = 3},
    {.text = U"넷", .value = 4},
    {.text = U"네", .value = 4},
    {.text = U"다섯", .value = 5},
    {.text = U"여섯", .value = 6},
    {.text = U"일곱", .value = 7},
    {.text = U"여덟", .value = 8},
    {.text = U"아홉", .value = 9},
});
constexpr auto kNativeTens = std::to_array<NumeralWord>({
    {.text = U"열", .value = 10},
    {.text = U"스물", .value = 20},
    {.text = U"스무", .value = 20},
    {.text = U"서른", .value = 30},
    {.text = U"마흔", .value = 40},
    {.text = U"쉰", .value = 50},
    {.text = U"예순", .value = 60},
    {.text = U"일흔", .value = 70},
    {.text = U"여든", .value = 80},
    {.text = U"아흔", .value = 90},
});

const NumeralWord* match(std::span<const NumeralWord> table, std::u32string_view s) {
  const auto it =
      std::ranges::find_if(table, [s](const NumeralWord& w) { return s.starts_with(w.text); });
  return it == table.end() ? nullptr : &*it;
}

constexpr std::u32string_view kArabicDigits = U"0123456789";

bool is_digit(char32_t c) { return kArabicDigits.find(c) != std::u32string_view::npos; }

struct Numeral {
  std::uint64_t value = 0;
  std::size_t length = 0;
  Reading reading = Reading::kArabic;
  bool needs_counter = false;       // a bare "이" or "두" is a numeral only before a counter
  bool digits_only = false;         // Arabic without units: keep the text ("010")
  std::uint64_t last_big_unit = 0;  // nonzero when the numeral ends in 만/억 ("2만 5천")
};

// Place-value parse of Sino syllables or Arabic digits with Sino units ("3천", "이십일").
class PlaceValue {
 public:
  bool add_digits(std::uint64_t value) {
    digits_ = (digits_.value_or(0) * kDecimal) + value;
    saw_digit_ = true;
    last_big_ = 0;
    return digits_ <= kMaxValue;
  }
  bool add_digit_run(std::u32string_view digits) {
    std::uint64_t value = 0;
    for (const char32_t d : digits) {
      value = (value * kDecimal) + (d - U'0');
      if (value > kMaxValue) {
        return false;
      }
    }
    return add_digits(value);
  }
  // "2.5" before a unit: the digits without the point, scaled down by the unit that follows.
  bool add_decimal(std::u32string_view whole, std::u32string_view fraction) {
    std::u32string digits(whole);
    digits += fraction;
    for (std::size_t k = 0; k < fraction.size(); ++k) {
      scale_ *= kDecimal;
    }
    return add_digit_run(digits);
  }
  bool add_small_unit(std::uint64_t unit) {
    const std::optional<std::uint64_t> scaled = scaled_by(digits_.value_or(1), unit);
    if (!scaled) {
      return false;
    }
    section_ += *scaled;
    digits_.reset();
    saw_unit_ = true;
    last_big_ = 0;
    return section_ <= kMaxValue;
  }
  bool add_big_unit(std::uint64_t unit) {
    const std::uint64_t sum = section_ + digits_.value_or(0);
    const std::optional<std::uint64_t> scaled = scaled_by(sum == 0 ? 1 : sum, unit);
    if (!scaled) {
      return false;
    }
    total_ += *scaled;
    section_ = 0;
    digits_.reset();
    saw_unit_ = true;
    last_big_ = unit;
    return total_ <= kMaxValue;
  }
  [[nodiscard]] std::uint64_t value() const { return total_ + section_ + digits_.value_or(0); }
  [[nodiscard]] bool saw_digit() const { return saw_digit_; }
  [[nodiscard]] bool saw_unit() const { return saw_unit_; }
  [[nodiscard]] std::uint64_t last_big_unit() const { return last_big_; }

 private:
  // value x unit, undoing a decimal's scale; none when that overflows or leaves a fraction.
  std::optional<std::uint64_t> scaled_by(std::uint64_t value, std::uint64_t unit) {
    if (value > kMaxValue / unit || (value * unit) % scale_ != 0) {
      return std::nullopt;
    }
    const std::uint64_t out = value * unit / scale_;
    scale_ = 1;
    return out;
  }

  std::uint64_t total_ = 0;
  std::uint64_t section_ = 0;
  std::optional<std::uint64_t> digits_;
  bool saw_digit_ = false;
  bool saw_unit_ = false;
  std::uint64_t last_big_ = 0;
  std::uint64_t scale_ = 1;  // 10^(digits after a decimal point) until a unit scales them
};

bool is_unit(char32_t c) {
  return kSmallUnits.find(c) != std::u32string_view::npos ||
         kBigUnits.find(c) != std::u32string_view::npos;
}

// Where the digits of a decimal starting at `point` end, when a unit follows them ("2.5만"); else
// `point`, so "2.5초" stays a decimal.
std::size_t decimal_before_unit(std::u32string_view s, std::size_t point) {
  if (point + 1 >= s.size() || s.at(point) != U'.' || !is_digit(s.at(point + 1))) {
    return point;
  }
  const std::size_t end = std::min(s.find_first_not_of(kArabicDigits, point + 1), s.size());
  return end < s.size() && is_unit(s.at(end)) ? end : point;
}

// Arabic numerals take only units after them, never Sino digit syllables: "3이" is 3 + particle.
std::optional<Numeral> parse_place_value(std::u32string_view s) {
  const bool arabic = !s.empty() && is_digit(s.front());
  PlaceValue pv;
  std::size_t pos = 0;
  bool unit_expected = false;
  while (pos < s.size()) {
    const char32_t c = s.at(pos);
    const std::size_t sino = arabic ? std::u32string_view::npos : kSinoDigits.find(c);
    const std::size_t small = kSmallUnits.find(c);
    const std::size_t big = kBigUnits.find(c);
    if (arabic && !unit_expected && is_digit(c)) {
      const std::size_t run = std::min(s.find_first_not_of(kArabicDigits, pos), s.size());
      const std::size_t fraction = decimal_before_unit(s, run);
      const bool ok = fraction == run ? pv.add_digit_run(s.substr(pos, run - pos))
                                      : pv.add_decimal(s.substr(pos, run - pos),
                                                       s.substr(run + 1, fraction - run - 1));
      if (!ok) {
        return std::nullopt;
      }
      pos = fraction;
      unit_expected = true;
      continue;
    }
    bool ok = true;
    if (sino != std::u32string_view::npos) {
      ok = pv.add_digits(sino);
    } else if (small != std::u32string_view::npos) {
      ok = pv.add_small_unit(kSmallUnitValues.at(small));
    } else if (big != std::u32string_view::npos) {
      ok = pv.add_big_unit(kBigUnitValues.at(big));
    } else {
      break;
    }
    if (!ok) {
      return std::nullopt;
    }
    ++pos;
    unit_expected = false;
  }
  if (pos == 0) {
    return std::nullopt;
  }
  return Numeral{
      .value = pv.value(),
      .length = pos,
      .reading = arabic ? Reading::kArabic : Reading::kSino,
      .needs_counter = !arabic && !(pv.saw_digit() && pv.saw_unit()),
      .digits_only = arabic && !pv.saw_unit(),
      .last_big_unit = pv.last_big_unit(),
  };
}

std::optional<Numeral> parse_native(std::u32string_view s) {
  const NumeralWord* tens = match(kNativeTens, s);
  const std::size_t tens_length = tens == nullptr ? 0 : tens->text.size();
  const NumeralWord* unit = match(kNativeUnits, s.substr(tens_length));
  if (tens == nullptr && unit == nullptr) {
    return std::nullopt;
  }
  return Numeral{
      .value = (tens == nullptr ? 0 : tens->value) + (unit == nullptr ? 0 : unit->value),
      .length = tens_length + (unit == nullptr ? 0 : unit->text.size()),
      .reading = Reading::kNative,
      .needs_counter = true,
  };
}

struct Spot {
  std::size_t word = 0;
  std::size_t pos = 0;
};

// A counter may follow in the same word ("두번") or start the next word ("두 번").
const Counter* counter_after(const std::vector<std::u32string>& words, Spot& end, Reading reading) {
  const bool next_word = end.pos == words.at(end.word).size() && end.word + 1 < words.size();
  if (next_word) {
    end = {.word = end.word + 1, .pos = 0};
  }
  const std::u32string_view rest = std::u32string_view(words.at(end.word)).substr(end.pos);
  const auto* it = std::ranges::find_if(kCounters, [&](const Counter& c) {
    return rest.starts_with(c.surface) && (reading == Reading::kArabic || reading == c.takes) &&
           (!c.own_word || next_word);
  });
  return it == kCounters.end() ? nullptr : it;
}

// Korean spaces numbers after 만 and 억 ("2만 5천"), so a smaller numeral opening the next word
// continues the number.
void merge_following(const std::vector<std::u32string>& words, Numeral& n, Spot& end) {
  while (n.last_big_unit != 0 && end.pos == words.at(end.word).size() &&
         end.word + 1 < words.size()) {
    const std::optional<Numeral> next = parse_place_value(words.at(end.word + 1));
    if (!next || next->needs_counter || next->value >= n.last_big_unit) {
      return;
    }
    n.value += next->value;
    n.last_big_unit = next->last_big_unit;
    end = {.word = end.word + 1, .pos = next->length};
  }
}

struct Found {
  Numeral numeral;
  Spot end;  // just past the numeral's last char
  const Counter* counter = nullptr;
  Spot counter_spot;
};

std::optional<Found> find_number(const std::vector<std::u32string>& words, Spot at) {
  const std::u32string_view s = std::u32string_view(words.at(at.word)).substr(at.pos);
  for (const auto parse : {&parse_native, &parse_place_value}) {
    std::optional<Numeral> n = parse(s);
    if (!n) {
      continue;
    }
    Spot end{.word = at.word, .pos = at.pos + n->length};
    merge_following(words, *n, end);
    Spot counter_spot = end;
    const Counter* counter = counter_after(words, counter_spot, n->reading);
    if (counter != nullptr || !n->needs_counter) {
      return Found{.numeral = *n, .end = end, .counter = counter, .counter_spot = counter_spot};
    }
  }
  return std::nullopt;
}

std::u32string digits_of(std::uint64_t value) {
  const std::string ascii = std::to_string(value);
  return {ascii.begin(), ascii.end()};
}

// Rewrites back to front so earlier positions stay valid; returns where scanning resumes.
std::size_t apply(std::vector<std::u32string>& words, Spot at, const Found& f) {
  if (f.counter != nullptr) {
    words.at(f.counter_spot.word)
        .replace(f.counter_spot.pos, f.counter->surface.size(), f.counter->canonical);
  }
  for (std::size_t k = f.end.word; k > at.word; --k) {
    words.at(k).erase(0, k == f.end.word ? f.end.pos : std::u32string::npos);
  }
  std::u32string& word = words.at(at.word);
  const std::size_t length = (f.end.word == at.word ? f.end.pos : word.size()) - at.pos;
  const std::u32string digits =
      f.numeral.digits_only ? word.substr(at.pos, length) : digits_of(f.numeral.value);
  word.replace(at.pos, length, digits);
  const bool counter_here = f.counter != nullptr && f.counter_spot.word == at.word;
  return at.pos + digits.size() + (counter_here ? f.counter->canonical.size() : 0);
}

// Spoken numerals start a word; only Arabic digits may start mid-word ("오후3시").
std::size_t rewrite_at(std::vector<std::u32string>& words, Spot at) {
  const std::u32string& word = words.at(at.word);
  const bool digit = is_digit(word.at(at.pos));
  if (at.pos != 0 && !digit) {
    return at.pos + 1;
  }
  if (const std::optional<Found> found = find_number(words, at)) {
    return apply(words, at, *found);
  }
  std::size_t next = at.pos + 1;
  while (digit && next < word.size() && is_digit(word.at(next))) {
    ++next;
  }
  return next;
}

}  // namespace

void unify_numbers(std::vector<std::u32string>& words) {
  for (std::size_t w = 0; w < words.size(); ++w) {
    std::size_t pos = 0;
    while (pos < words.at(w).size()) {
      pos = rewrite_at(words, {.word = w, .pos = pos});
    }
  }
}

}  // namespace democue::compare
