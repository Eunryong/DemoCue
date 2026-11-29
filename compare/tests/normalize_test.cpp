#include "democue/compare/normalize.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace democue::compare {
namespace {

TEST(NormalizeTest, DropsSpacingAndPunctuation) {
  EXPECT_EQ(normalize_text("추천해 줘요."), "추천해줘요");
  EXPECT_EQ(normalize_text("추천해줘요"), "추천해줘요");
  EXPECT_EQ(normalize_text("“설정” 창에서, 화면을!"), "설정창에서화면을");
}

TEST(NormalizeTest, ComposesConjoiningJamo) {
  EXPECT_EQ(normalize_text("각속"), "각속");
  EXPECT_EQ(normalize_text("가"), "가");
  EXPECT_EQ(normalize_text("각"), "각");
}

TEST(NormalizeTest, FoldsFullwidthAndLowercases) {
  EXPECT_EQ(normalize_text("ＤｅｍｏＣｕｅ１２"), "democue12");
  EXPECT_EQ(normalize_text("WiFi 설정"), "wifi설정");
}

TEST(NormalizeTest, PercentBecomesAWord) { EXPECT_EQ(normalize_text("78%"), "78퍼센트"); }

TEST(NormalizeTest, DropsInvalidUtf8WithoutThrowing) {
  EXPECT_EQ(normalize_text("가\xff나"), "가나");
  EXPECT_EQ(normalize_text("가\xea\xb0"), "가");
  EXPECT_EQ(normalize_text("\xc0\xaf가"), "가");
}

TEST(NormalizeTest, RemovesDigitGroupingCommas) { EXPECT_EQ(normalize_text("3,000원"), "3000원"); }

TEST(NormalizeTest, KeepsADecimalPointBetweenDigits) {
  EXPECT_EQ(normalize_text("2.5초"), "2.5초");
  EXPECT_EQ(normalize_text("25초."), "25초");
}

TEST(NormalizeTest, MapsEveryCharToItsSourceWord) {
  const std::vector<std::string> words{"안녕,", "...", "세상"};
  const NormText norm = normalize(words);
  EXPECT_EQ(norm.chars, U"안녕세상");
  EXPECT_EQ(norm.src, (std::vector<std::uint32_t>{0, 0, 2, 2}));
}

TEST(NormalizeTest, SplitsOnAsciiAndIdeographicSpace) {
  EXPECT_EQ(split_words("가  나\t다\u3000라\n"),
            (std::vector<std::string>{"가", "나", "다", "라"}));
  EXPECT_TRUE(split_words(" \t ").empty());
}

}  // namespace
}  // namespace democue::compare
