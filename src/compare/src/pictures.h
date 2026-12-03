#pragma once

#include <optional>
#include <string_view>

#include "democue/compare/snapshot.h"
#include "screen.h"

namespace democue::compare {

// The picture class a content term names, such as 지도 for map, or none. Narration names a
// picture with a closed set of words, so a table is enough (docs/decisions/picture-encoder.md).
std::optional<std::string_view> picture_class(std::u32string_view term);

// The screen's score for the class when it reaches that class's threshold.
const PictureScore* shown_picture(const ScreenText& screen, std::string_view cls);

}  // namespace democue::compare
