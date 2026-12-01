#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "democue/compare/normalize.h"

namespace democue::compare {
namespace {

// Number readings TTS speaks and whisper writes for the same script (eval/synthetic, grounding).
TEST(NumberReadingTest, WonAmountsMeetAtOneValue) {
  for (const char* text : {"삼천 원", "3천원", "3천 원", "3,000원", "3000원", "삼천원"}) {
    EXPECT_EQ(normalize_text(text), "3000원") << text;
  }
  EXPECT_EQ(normalize_text("2만 5천 원"), "25000원");
  EXPECT_EQ(normalize_text("이만 오천 원"), "25000원");
  EXPECT_EQ(normalize_text("만 원"), "10000원");
}

// Whisper writes "이만 오천 원" as "2.5만 원"; a decimal before a unit scales to a whole value.
TEST(NumberReadingTest, DecimalBeforeAUnitMeetsItsSpokenForm) {
  EXPECT_EQ(normalize_text("2.5만 원"), "25000원");
  EXPECT_EQ(normalize_text("2.5만원"), "25000원");
  EXPECT_EQ(normalize_text("1.2천 명"), "1200명");
  EXPECT_EQ(normalize_text("이만 오천 원"), normalize_text("2.5만 원"));
}

// Without a unit after it the decimal stays: "2.5초" is not "25초".
TEST(NumberReadingTest, DecimalWithoutAUnitStays) {
  EXPECT_EQ(normalize_text("2.5초"), "2.5초");
  EXPECT_EQ(normalize_text("1.5배"), "1.5배");
}

TEST(NumberReadingTest, NativeNumeralWithCounterBecomesDigits) {
  EXPECT_EQ(normalize_text("한 시간"), "1시간");
  EXPECT_EQ(normalize_text("1시간"), "1시간");
  EXPECT_EQ(normalize_text("열두 시"), "12시");
  EXPECT_EQ(normalize_text("스무 개"), "20개");
  EXPECT_EQ(normalize_text("네 명"), "4명");
}

TEST(NumberReadingTest, BeonAndHoeAreOneCounter) {
  EXPECT_EQ(normalize_text("두 번"), "2회");
  EXPECT_EQ(normalize_text("두번"), "2회");
  EXPECT_EQ(normalize_text("2회"), "2회");
  EXPECT_EQ(normalize_text("이 회"), "2회");
  EXPECT_EQ(normalize_text("세 번"), "3회");
  EXPECT_EQ(normalize_text("3번"), "3회");
}

// "일 번 버튼" reads the number 1 of "1번 버튼"; only its own word, since "이번" is "this time".
TEST(NumberReadingTest, SinoNumeralBeforeASpacedBeonIsANumber) {
  EXPECT_EQ(normalize_text("일 번"), "1회");
  EXPECT_EQ(normalize_text("이십 번"), "20회");
  EXPECT_EQ(normalize_text("이번"), "이번");
}

TEST(NumberReadingTest, UnitsMeetTheirSpokenForm) {
  EXPECT_EQ(normalize_text("21km예요"), "21킬로미터예요");
  EXPECT_EQ(normalize_text("이십일 킬로미터예요"), "21킬로미터예요");
  EXPECT_EQ(normalize_text("78%"), "78퍼센트");
  EXPECT_EQ(normalize_text("칠십팔 퍼센트"), "78퍼센트");
}

TEST(NumberReadingTest, ClockTimesMeet) {
  EXPECT_EQ(normalize_text("오후 3시 12분에"), "오후3시12분에");
  EXPECT_EQ(normalize_text("오후 세 시 십이 분에"), "오후3시12분에");
  EXPECT_EQ(normalize_text("오후3시12분에"), "오후3시12분에");
}

TEST(NumberReadingTest, WordsThatOnlyLookLikeNumeralsStay) {
  for (const char* text : {
           "한눈에",
           "이번",
           "세상",
           "한국",
           "오늘",
           "일정",
           "만나요",
           "천천히",
           "사이",
           "이것만",
           "열어요",
           "백화점",
       }) {
    EXPECT_EQ(normalize_text(text), text) << text;
  }
  EXPECT_EQ(normalize_text("이 화면"), "이화면");
}

TEST(NumberReadingTest, DigitStringsKeepTheirText) {
  EXPECT_EQ(normalize_text("010"), "010");
  EXPECT_EQ(normalize_text("9999999999999원"), "9999999999999원");
}

TEST(NumberReadingTest, RewrittenDigitsBelongToTheWordTheNumeralStartedIn) {
  const std::vector<std::string> words{"삼천", "원을"};
  const NormText norm = normalize(words);
  EXPECT_EQ(norm.chars, U"3000원을");
  EXPECT_EQ(norm.src, (std::vector<std::uint32_t>{0, 0, 0, 0, 1, 1}));

  const std::vector<std::string> split{"2만", "5천", "원"};
  const NormText merged = normalize(split);
  EXPECT_EQ(merged.chars, U"25000원");
  EXPECT_EQ(merged.src, (std::vector<std::uint32_t>{0, 0, 0, 0, 0, 2}));
}

}  // namespace
}  // namespace democue::compare
