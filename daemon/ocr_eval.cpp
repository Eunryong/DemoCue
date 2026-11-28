#include "ocr_eval.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "democue/ocr.h"

namespace democue::dev {

namespace {

// Two boxes share a line when their vertical overlap covers this much of the shorter box.
constexpr float kSameLineOverlap = 0.5F;

// UTF-8 per RFC 3629: a lead byte matches (byte & mask) == value; anything that decodes below
// `min` is an overlong form.
struct LeadByte {
  unsigned mask;
  unsigned value;
  unsigned payload;
  char32_t min;
};
constexpr std::array<LeadByte, 4> kLeadBytes{
    {
        {.mask = 0x80U, .value = 0x00U, .payload = 0x7FU, .min = 0x0},
        {.mask = 0xE0U, .value = 0xC0U, .payload = 0x1FU, .min = 0x80},
        {.mask = 0xF0U, .value = 0xE0U, .payload = 0x0FU, .min = 0x800},
        {.mask = 0xF8U, .value = 0xF0U, .payload = 0x07U, .min = 0x10000},
    },
};
constexpr unsigned kContinuationMask = 0xC0U;
constexpr unsigned kContinuationValue = 0x80U;
constexpr unsigned kContinuationPayload = 0x3FU;
constexpr unsigned kContinuationBits = 6;
constexpr char32_t kMaxCodePoint = 0x10FFFF;
constexpr char32_t kSurrogateFirst = 0xD800;
constexpr char32_t kSurrogateLast = 0xDFFF;

constexpr std::u32string_view kWhitespace = U" \t\n\v\f\r 　";

std::u32string strip_whitespace(std::u32string_view text) {
  std::u32string out;
  std::ranges::copy_if(text, std::back_inserter(out),
                       [](char32_t c) { return kWhitespace.find(c) == std::u32string_view::npos; });
  return out;
}

struct Extent {
  float top;
  float bottom;
  float left;
};

Extent extent_of(const Quad& q) {
  const auto [top, bottom] = std::ranges::minmax(q, {}, &cv::Point2f::y);
  return {.top = top.y, .bottom = bottom.y, .left = std::ranges::min(q, {}, &cv::Point2f::x).x};
}

bool same_line(const Extent& a, const Extent& b) {
  const float overlap = std::min(a.bottom, b.bottom) - std::max(a.top, b.top);
  const float shorter = std::min(a.bottom - a.top, b.bottom - b.top);
  return overlap >= kSameLineOverlap * shorter;
}

struct Match {
  std::size_t cost;
  std::size_t begin;
  std::size_t end;
};

// Approximate substring search (Sellers): the cheapest edit of `line` into any stretch of `text`.
// A taken character never equals a label character, so a line pays for any character an earlier
// line already matched.
Match closest_stretch(std::u32string_view line, std::u32string_view text,
                      const std::vector<bool>& taken) {
  const std::size_t width = text.size() + 1;
  std::vector<std::size_t> cost((line.size() + 1) * width, 0);
  const auto at = [&](std::size_t i, std::size_t j) -> std::size_t& {
    return cost.at((i * width) + j);
  };
  for (std::size_t i = 1; i <= line.size(); ++i) {
    at(i, 0) = i;
    for (std::size_t j = 1; j <= text.size(); ++j) {
      const bool same = !taken.at(j - 1) && line.at(i - 1) == text.at(j - 1);
      at(i, j) = std::min({at(i - 1, j) + 1, at(i, j - 1) + 1, at(i - 1, j - 1) + (same ? 0 : 1)});
    }
  }
  Match best{.cost = line.size(), .begin = 0, .end = 0};
  for (std::size_t j = 1; j <= text.size(); ++j) {
    if (at(line.size(), j) < best.cost) {
      best = {.cost = at(line.size(), j), .begin = 0, .end = j};
    }
  }
  if (best.end == 0) {
    return best;
  }
  // Walk back to where the stretch starts, preferring the diagonal.
  std::size_t i = line.size();
  std::size_t j = best.end;
  while (i > 0 && j > 0) {
    const bool same = !taken.at(j - 1) && line.at(i - 1) == text.at(j - 1);
    if (at(i, j) == at(i - 1, j - 1) + (same ? 0 : 1)) {
      --i;
      --j;
    } else if (at(i, j) == at(i - 1, j) + 1) {
      --i;
    } else {
      --j;
    }
  }
  best.begin = j;
  return best;
}

// Returns {recognition distance, OCR characters left unmatched}.
std::pair<std::size_t, std::size_t> match_lines(const std::vector<LabelLine>& labels,
                                                std::u32string_view text) {
  // Longest lines pick first so short lines do not take the characters long ones need.
  std::vector<const LabelLine*> order;
  order.reserve(labels.size());
  for (const auto& line : labels) {
    order.push_back(&line);
  }
  std::ranges::stable_sort(order, std::greater{},
                           [](const LabelLine* l) { return l->text.size(); });

  std::vector<bool> taken(text.size(), false);
  std::size_t distance = 0;
  for (const LabelLine* line : order) {
    const Match m = closest_stretch(line->text, text, taken);
    distance += m.cost;
    std::fill(taken.begin() + static_cast<std::ptrdiff_t>(m.begin),
              taken.begin() + static_cast<std::ptrdiff_t>(m.end), true);
  }
  return {distance, static_cast<std::size_t>(std::ranges::count(taken, false))};
}

}  // namespace

ImageScore& operator+=(ImageScore& total, const ImageScore& image) {
  total.label_chars += image.label_chars;
  total.distance += image.distance;
  total.recognition_distance += image.recognition_distance;
  total.ocr_chars += image.ocr_chars;
  total.noise_chars += image.noise_chars;
  total.key_total += image.key_total;
  total.key_recalled += image.key_recalled;
  return total;
}

std::optional<std::u32string> decode_utf8(std::string_view utf8) {
  std::u32string out;
  while (!utf8.empty()) {
    const auto lead = static_cast<unsigned char>(utf8.front());
    const auto* const kind = std::ranges::find_if(
        kLeadBytes, [&](const LeadByte& b) { return (lead & b.mask) == b.value; });
    const auto length =
        static_cast<std::size_t>(std::ranges::distance(kLeadBytes.begin(), kind)) + 1;
    if (kind == kLeadBytes.end() || length > utf8.size()) {
      return std::nullopt;
    }
    auto cp = static_cast<char32_t>(lead & kind->payload);
    for (const char c : utf8.substr(1, length - 1)) {
      const auto next = static_cast<unsigned char>(c);
      if ((next & kContinuationMask) != kContinuationValue) {
        return std::nullopt;
      }
      cp = (cp << kContinuationBits) | (next & kContinuationPayload);
    }
    if (cp < kind->min || cp > kMaxCodePoint || (cp >= kSurrogateFirst && cp <= kSurrogateLast)) {
      return std::nullopt;
    }
    out.push_back(cp);
    utf8.remove_prefix(length);
  }
  return out;
}

std::optional<std::vector<LabelLine>> parse_labels(std::string_view content) {
  const auto decoded = decode_utf8(content);
  if (!decoded) {
    return std::nullopt;
  }
  std::vector<LabelLine> lines;
  std::u32string_view rest = *decoded;
  while (!rest.empty()) {
    const std::size_t end = std::min(rest.find(U'\n'), rest.size());
    std::u32string_view line = rest.substr(0, end);
    rest.remove_prefix(std::min(end + 1, rest.size()));
    const bool key = line.starts_with(U"* ");
    if (key || line.starts_with(U"@ ")) {
      line.remove_prefix(2);
    }
    std::u32string text = strip_whitespace(line);
    if (!text.empty()) {
      lines.push_back({.text = std::move(text), .key = key});
    }
  }
  return lines;
}

std::vector<std::size_t> reading_order(const std::vector<OcrBlock>& blocks) {
  struct Indexed {
    std::size_t index;
    Extent extent;
  };
  std::vector<Indexed> by_center;
  by_center.reserve(blocks.size());
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    by_center.push_back({.index = i, .extent = extent_of(blocks.at(i).box)});
  }
  std::ranges::stable_sort(by_center, {},
                           [](const Indexed& b) { return b.extent.top + b.extent.bottom; });

  std::vector<std::size_t> order;
  auto line_start = by_center.begin();
  for (auto it = by_center.begin();; ++it) {
    // The topmost box of a line is its seed; later boxes join while they overlap the seed.
    if (it != by_center.end() && same_line(line_start->extent, it->extent)) {
      continue;
    }
    std::vector<Indexed> line(line_start, it);
    std::ranges::stable_sort(line, {}, [](const Indexed& b) { return b.extent.left; });
    std::ranges::transform(line, std::back_inserter(order), &Indexed::index);
    if (it == by_center.end()) {
      return order;
    }
    line_start = it;
  }
}

std::size_t edit_distance(std::u32string_view a, std::u32string_view b) {
  std::vector<std::size_t> row(b.size() + 1);
  std::iota(row.begin(), row.end(), 0);
  for (std::size_t i = 1; i <= a.size(); ++i) {
    std::size_t diagonal = row.front();
    row.front() = i;
    for (std::size_t j = 1; j <= b.size(); ++j) {
      const std::size_t substitute = diagonal + (a.at(i - 1) == b.at(j - 1) ? 0 : 1);
      diagonal = row.at(j);
      row.at(j) = std::min({row.at(j) + 1, row.at(j - 1) + 1, substitute});
    }
  }
  return row.back();
}

ImageScore score_image(const std::vector<LabelLine>& labels,
                       const std::vector<std::u32string>& ocr_texts) {
  std::u32string ocr_text;
  for (const auto& text : ocr_texts) {
    ocr_text += strip_whitespace(text);
  }
  ImageScore score;
  std::u32string label_text;
  for (const auto& line : labels) {
    label_text += line.text;
    if (line.key) {
      ++score.key_total;
      score.key_recalled += ocr_text.find(line.text) != std::u32string::npos ? 1 : 0;
    }
  }
  score.label_chars = label_text.size();
  score.distance = edit_distance(label_text, ocr_text);
  score.ocr_chars = ocr_text.size();
  std::tie(score.recognition_distance, score.noise_chars) = match_lines(labels, ocr_text);
  return score;
}

double percentile(std::vector<double> values, double p) {
  constexpr double kPercent = 100.0;
  assert(!values.empty() && p > 0 && p <= kPercent);
  std::ranges::sort(values);
  const auto rank =
      static_cast<std::size_t>(std::ceil(p / kPercent * static_cast<double>(values.size())));
  return values.at(rank - 1);
}

}  // namespace democue::dev
