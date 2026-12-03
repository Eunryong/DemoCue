#include "screen.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "democue/compare/snapshot.h"

namespace democue::compare {
namespace {

constexpr int kWidth = 1920;
constexpr int kHeight = 1080;

ScreenBlock block(std::string text, Box box) {
  return {.text = std::move(text), .confidence = 1, .box = box};
}

std::vector<std::string> texts(const std::vector<TextBlock>& blocks) {
  std::vector<std::string> out;
  out.reserve(blocks.size());
  for (const TextBlock& b : blocks) {
    out.push_back(b.text);
  }
  return out;
}

// Geometry of syn_car_04: the burned-in subtitle, the two temperature readouts on the bottom bar
// and an icon read as a letter just off the middle.
TEST(ScreenTest, BottomCentredBlockIsASubtitle) {
  const OcrResult ocr{
      .image_w = kWidth,
      .image_h = kHeight,
      .blocks =
          {
              block("22.0°", {.x = 50, .y = 875, .w = 62, .h = 20}),
              block("d", {.x = 876, .y = 878, .w = 34, .h = 18}),
              block("주행 중에는 현재 속도와 기어, 배터리 잔량을 멀리서도 잘 보이게 큰 글씨로 "
                    "보여줘요",
                    {.x = 373, .y = 990, .w = 1167, .h = 36}),
          },
  };
  const ScreenText screen = read_screen(4, ocr);
  EXPECT_EQ(texts(screen.ui), (std::vector<std::string>{"22.0°", "d"}));
  ASSERT_EQ(screen.subtitles.size(), 1U);
  EXPECT_EQ(screen.subtitles.at(0).index, 2U);
}

TEST(ScreenTest, NoSubtitleWhenNothingIsCentredAtTheBottom) {
  // A button on the right half and a centred caption high above the bottom band (food, work).
  const OcrResult ocr{
      .image_w = kWidth,
      .image_h = kHeight,
      .blocks =
          {
              block("장바구니 담기 16,900원", {.x = 1291, .y = 880, .w = 165, .h = 22}),
              block("흩어진 일과 대화를 한 화면에", {.x = 736, .y = 680, .w = 448, .h = 30}),
          },
  };
  const ScreenText screen = read_screen(0, ocr);
  EXPECT_TRUE(screen.subtitles.empty());
  EXPECT_EQ(screen.ui.size(), 2U);
}

// A page header is text clearly taller than the screen's usual text.
TEST(ScreenTest, ClearlyTallerTextIsATitle) {
  const OcrResult ocr{
      .image_w = kWidth,
      .image_h = kHeight,
      .blocks =
          {
              block("이번 길을 돌아봐요", {.x = 100, .y = 80, .w = 400, .h = 48}),
              block("구간별 기록", {.x = 600, .y = 200, .w = 200, .h = 24}),
              block("다음에는 이렇게", {.x = 600, .y = 400, .w = 220, .h = 26}),
              block("잘한 습관", {.x = 600, .y = 600, .w = 160, .h = 24}),
          },
  };
  const ScreenText screen = read_screen(0, ocr);
  ASSERT_EQ(screen.ui.size(), 4U);
  EXPECT_TRUE(screen.ui.at(0).title);
  EXPECT_FALSE(screen.ui.at(1).title);
  EXPECT_FALSE(screen.ui.at(2).title);
}

TEST(ScreenTest, ShortBlocksDoNotCountAsText) {
  const OcrResult ocr{
      .image_w = kWidth,
      .image_h = kHeight,
      .blocks = {block("Q", {}), block("MY", {}), block("급가속 2회", {})},
  };
  const ScreenText screen = read_screen(0, ocr);
  ASSERT_EQ(screen.ui.size(), 3U);
  EXPECT_FALSE(counts_as_text(screen.ui.at(0)));
  EXPECT_FALSE(counts_as_text(screen.ui.at(1)));
  EXPECT_TRUE(counts_as_text(screen.ui.at(2)));
}

}  // namespace
}  // namespace democue::compare
