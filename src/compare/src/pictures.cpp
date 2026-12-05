#include "pictures.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <utility>

#include "democue/compare/snapshot.h"
#include "screen.h"

namespace democue::compare {
namespace {

// Normalized words (7.1, particle stripped) that name a picture. A term naming one starts with
// it, so 막대그래프 and 지도앱 count.
constexpr std::array<std::pair<std::u32string_view, std::string_view>, 15> kWords{
    {
        {U"캐릭터", "character"},
        {U"마스코트", "character"},
        {U"아바타", "character"},
        {U"지도", "map"},
        {U"사진", "image"},
        {U"이미지", "image"},
        {U"그림", "image"},
        {U"일러스트", "image"},
        {U"차트", "chart"},
        {U"그래프", "chart"},
        {U"도표", "chart"},
        {U"다이어그램", "chart"},
        {U"막대", "chart"},
        {U"도넛", "chart"},
        {U"파이", "chart"},
    },
};

// English picture nouns matched as exact singular or regular plural so short roots like "bar"
// do not match unrelated words ("sidebar").
constexpr std::array<std::pair<std::u32string_view, std::string_view>, 12> kEnglishWords{
    {
        {U"character", "character"},
        {U"mascot", "character"},
        {U"avatar", "character"},
        {U"map", "map"},
        {U"photo", "image"},
        {U"image", "image"},
        {U"picture", "image"},
        {U"illustration", "image"},
        {U"chart", "chart"},
        {U"graph", "chart"},
        {U"diagram", "chart"},
        {U"plot", "chart"},
    },
};

bool matches_english_noun(std::u32string_view term, std::u32string_view noun) {
  if (term == noun) {
    return true;
  }
  return term.size() == noun.size() + 1 && term.starts_with(noun) && term.back() == U's';
}

// Per class, the best-F1 threshold of PE-Core-B-16 at 224 px on the 60 eval frames
// (docs/decisions/picture-encoder.md). Chart has 2 positives, so its value is the synthetic set's.
constexpr std::array<std::pair<std::string_view, float>, 4> kThreshold{
    {
        {"character", 0.169F},
        {"map", 0.201F},
        {"image", 0.201F},
        {"chart", 0.226F},
    },
};

}  // namespace

std::optional<std::string_view> picture_class(std::u32string_view term) {
  const auto* hit = std::ranges::find_if(
      kWords, [&](const auto& entry) { return term.starts_with(entry.first); });
  if (hit != kWords.end()) {
    return hit->second;
  }
  const auto* en = std::ranges::find_if(
      kEnglishWords, [&](const auto& entry) { return matches_english_noun(term, entry.first); });
  return en != kEnglishWords.end() ? std::optional(en->second) : std::nullopt;
}

const PictureScore* shown_picture(const ScreenText& screen, std::string_view cls) {
  const auto* threshold =
      std::ranges::find_if(kThreshold, [&](const auto& entry) { return entry.first == cls; });
  const auto picture =
      std::ranges::find_if(screen.pictures, [&](const PictureScore& p) { return p.cls == cls; });
  if (threshold == kThreshold.end() || picture == screen.pictures.end() ||
      picture->score < threshold->second) {
    return nullptr;
  }
  return &*picture;
}

}  // namespace democue::compare
