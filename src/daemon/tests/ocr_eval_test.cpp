#include "ocr_eval.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

#include "democue/ocr.h"

namespace {

using democue::OcrBlock;
using democue::dev::ImageScore;
using democue::dev::LabelLine;

OcrBlock block_at(float x, float y, float w, float h) {
  return {
      .text = {},
      .confidence = 1.0F,
      .box = {{{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}},
  };
}

std::vector<LabelLine> labels(const std::vector<std::u32string>& lines) {
  std::vector<LabelLine> out;
  out.reserve(lines.size());
  for (const auto& line : lines) {
    out.push_back({.text = line, .key = false});
  }
  return out;
}

TEST(DecodeUtf8, HangulSyllableIsOneCodePoint) {
  EXPECT_EQ(democue::dev::decode_utf8("눈티 A"), std::u32string{U"눈티 A"});
  EXPECT_EQ(democue::dev::decode_utf8("눈티").value_or(U"").size(), 2U);
}

TEST(DecodeUtf8, RejectsInvalidAndTruncatedSequences) {
  EXPECT_FALSE(democue::dev::decode_utf8("\xff").has_value());
  EXPECT_FALSE(democue::dev::decode_utf8("\xeb\x88").has_value());
  EXPECT_FALSE(democue::dev::decode_utf8("\xc0\xaf").has_value());
}

TEST(ParseLabels, StripsPrefixesAndAllWhitespaceAndMarksOnlyStarLinesAsKey) {
  const auto parsed =
      democue::dev::parse_labels("@ 눈티 / 경로 확인\r\n출발 전\n\n* 눈티와 대화\n");
  const auto lines = parsed.value_or(std::vector<LabelLine>{});
  ASSERT_EQ(lines.size(), 3U);
  EXPECT_EQ(lines.at(0).text, U"눈티/경로확인");
  EXPECT_FALSE(lines.at(0).key);
  EXPECT_EQ(lines.at(1).text, U"출발전");
  EXPECT_FALSE(lines.at(1).key);
  EXPECT_EQ(lines.at(2).text, U"눈티와대화");
  EXPECT_TRUE(lines.at(2).key);
}

TEST(ParseLabels, RejectsInvalidUtf8) {
  EXPECT_FALSE(democue::dev::parse_labels("ok\n\xff\n").has_value());
}

TEST(EditDistance, CountsCodePointEdits) {
  EXPECT_EQ(democue::dev::edit_distance(U"", U""), 0U);
  EXPECT_EQ(democue::dev::edit_distance(U"목적지", U""), 3U);
  EXPECT_EQ(democue::dev::edit_distance(U"", U"목적지"), 3U);
  EXPECT_EQ(democue::dev::edit_distance(U"꺄!", U"꺅!"), 1U);
  EXPECT_EQ(democue::dev::edit_distance(U"kitten", U"sitting"), 3U);
}

TEST(ReadingOrder, GroupsVerticallyOverlappingBoxesIntoLinesLeftToRight) {
  const std::vector<OcrBlock> blocks{
      block_at(300, 104, 50, 20),  // second line, right
      block_at(10, 12, 80, 20),    // first line, left
      block_at(10, 100, 50, 22),   // second line, left
      block_at(200, 8, 80, 20),    // first line, right, slightly higher
  };
  EXPECT_EQ(democue::dev::reading_order(blocks), (std::vector<std::size_t>{1, 3, 2, 0}));
}

TEST(ReadingOrder, KeepsBarelyOverlappingBoxesOnSeparateLines) {
  const std::vector<OcrBlock> blocks{block_at(200, 16, 50, 20), block_at(10, 0, 50, 20)};
  EXPECT_EQ(democue::dev::reading_order(blocks), (std::vector<std::size_t>{1, 0}));
}

TEST(ScoreImage, PerfectReadIgnoresBlockSegmentationAndSpaces) {
  const ImageScore s = democue::dev::score_image(labels({U"상무초밥분당서현점", U"76점"}),
                                                 {U"상무초밥 분당", U"서현점 76", U"점"});
  EXPECT_EQ(s.label_chars, 12U);
  EXPECT_EQ(s.distance, 0U);
}

TEST(ScoreImage, ExtraOcrTextCountsAsInsertionsAndNoise) {
  const ImageScore s = democue::dev::score_image(labels({U"목적지"}), {U"목적지", U"Q"});
  EXPECT_EQ(s.distance, 1U);
  EXPECT_EQ(s.recognition_distance, 0U);
  EXPECT_EQ(s.ocr_chars, 4U);
  EXPECT_EQ(s.noise_chars, 1U);
}

TEST(ScoreImage, RecognitionDistanceIgnoresLineOrder) {
  const ImageScore s =
      democue::dev::score_image(labels({U"출발전", U"눈티와대화"}), {U"눈티와 대화", U"출발 전"});
  EXPECT_GT(s.distance, 0U);
  EXPECT_EQ(s.recognition_distance, 0U);
  EXPECT_EQ(s.noise_chars, 0U);
}

TEST(ScoreImage, RecognitionDistanceIgnoresLinesMergedIntoOneBlock) {
  const ImageScore s = democue::dev::score_image(labels({U"4.8(1,203)", U"1.2km", U"25~35분"}),
                                                 {U"4.8 (1,203)| 1.2km| 25~35분"});
  EXPECT_EQ(s.recognition_distance, 0U);
  EXPECT_EQ(s.noise_chars, 2U);
}

TEST(ScoreImage, RecognitionDistanceCountsMisreadCharacters) {
  const ImageScore s =
      democue::dev::score_image(labels({U"픽업시간", U"장바구니"}), {U"장바구니", U"피업 시간"});
  EXPECT_EQ(s.recognition_distance, 1U);
  EXPECT_EQ(s.noise_chars, 0U);
}

TEST(ScoreImage, RecognitionChargesUnreadLabelLinesInFull) {
  const ImageScore s = democue::dev::score_image(labels({U"출발전", U"목적지"}), {U"출발전"});
  EXPECT_EQ(s.recognition_distance, 3U);
}

TEST(ScoreImage, RepeatedLabelLinesCannotShareOneOcrOccurrence) {
  const ImageScore s = democue::dev::score_image(labels({U"눈티", U"눈티"}), {U"눈티"});
  EXPECT_EQ(s.recognition_distance, 2U);
}

TEST(ScoreImage, KeyLineIsRecalledWhenItAppearsInsideTheOcrText) {
  const std::vector<LabelLine> lines{
      {.text = U"눈티만들기", .key = true},
      {.text = U"내눈티", .key = true},
  };
  const ImageScore s = democue::dev::score_image(lines, {U"다음 눈티 만들기", U"내 눈"});
  EXPECT_EQ(s.key_total, 2U);
  EXPECT_EQ(s.key_recalled, 1U);
}

TEST(ImageScore, SumsCountsForMicroAverage) {
  constexpr ImageScore kFirst{
      .label_chars = 10,
      .distance = 1,
      .recognition_distance = 1,
      .ocr_chars = 12,
      .noise_chars = 2,
      .key_total = 2,
      .key_recalled = 2,
  };
  constexpr ImageScore kSecond{
      .label_chars = 30,
      .distance = 5,
      .recognition_distance = 3,
      .ocr_chars = 31,
      .noise_chars = 0,
      .key_total = 1,
      .key_recalled = 0,
  };
  ImageScore total;
  total += kFirst;
  total += kSecond;
  EXPECT_EQ(total.label_chars, kFirst.label_chars + kSecond.label_chars);
  EXPECT_EQ(total.distance, kFirst.distance + kSecond.distance);
  EXPECT_EQ(total.recognition_distance, kFirst.recognition_distance + kSecond.recognition_distance);
  EXPECT_EQ(total.ocr_chars, kFirst.ocr_chars + kSecond.ocr_chars);
  EXPECT_EQ(total.noise_chars, kFirst.noise_chars + kSecond.noise_chars);
  EXPECT_EQ(total.key_total, kFirst.key_total + kSecond.key_total);
  EXPECT_EQ(total.key_recalled, kFirst.key_recalled + kSecond.key_recalled);
}

TEST(Percentile, UsesNearestRankOverTheStageOneSampleCount) {
  constexpr int kSamples = 26;
  constexpr double kMedian = 50;
  constexpr double kP95 = 95;
  constexpr double kMax = 100;
  std::vector<double> values;
  for (int i = kSamples; i >= 1; --i) {
    values.push_back(i);
  }
  // Nearest rank: ceil(p / 100 * n), so p50 of 26 is the 13th value and p95 the 25th.
  EXPECT_DOUBLE_EQ(democue::dev::percentile(values, kMedian), kSamples / 2.0);
  EXPECT_DOUBLE_EQ(democue::dev::percentile(values, kP95), kSamples - 1);
  EXPECT_DOUBLE_EQ(democue::dev::percentile(values, kMax), kSamples);
}

}  // namespace
