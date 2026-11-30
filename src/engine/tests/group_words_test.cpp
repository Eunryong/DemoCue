#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "democue/asr.h"
#include "democue/speech.h"

namespace democue {
namespace {

constexpr std::int64_t kOrigin = 1000;

std::vector<std::string> texts(const std::vector<Word>& words) {
  std::vector<std::string> out;
  out.reserve(words.size());
  for (const Word& w : words) {
    out.push_back(w.text);
  }
  return out;
}

TEST(GroupWordsTest, ASpaceStartsAWordAndSplitSyllableBytesAreJoined) {
  // "안" is EC 95 88; byte-level BPE may split it across tokens.
  const std::vector<RawToken> tokens{
      {.bytes = " 운", .t0_cs = 0, .t1_cs = 20, .prob = 0.9F},
      {.bytes = "전이", .t0_cs = 20, .t1_cs = 50, .prob = 0.7F},
      {.bytes = " \xEC\x95", .t0_cs = 50, .t1_cs = 60, .prob = 1.0F},
      {.bytes = "\x88", .t0_cs = 60, .t1_cs = 70, .prob = 0.5F},
      {.bytes = "녕", .t0_cs = 70, .t1_cs = 90, .prob = 0.6F},
  };
  const std::vector<Word> words = group_words(tokens, kOrigin);
  ASSERT_EQ(texts(words), (std::vector<std::string>{"운전이", "안녕"}));
  EXPECT_EQ(words.at(0).t_start_ms, 1000);
  EXPECT_EQ(words.at(0).t_end_ms, 1500);
  EXPECT_FLOAT_EQ(words.at(0).prob, 0.8F);
  EXPECT_EQ(words.at(1).t_start_ms, 1500);
  EXPECT_EQ(words.at(1).t_end_ms, 1900);
  EXPECT_FLOAT_EQ(words.at(1).prob, 0.7F);
}

TEST(GroupWordsTest, PunctuationStaysWithItsWord) {
  const std::vector<RawToken> tokens{
      {.bytes = " 동반자", .t0_cs = 0, .t1_cs = 40, .prob = 1},
      {.bytes = ",", .t0_cs = 40, .t1_cs = 41, .prob = 1},
      {.bytes = " 길벗", .t0_cs = 60, .t1_cs = 90, .prob = 1},
  };
  EXPECT_EQ(texts(group_words(tokens, 0)), (std::vector<std::string>{"동반자,", "길벗"}));
}

TEST(GroupWordsTest, ATrailingIncompleteSyllableIsCut) {
  const std::vector<RawToken> tokens{
      {.bytes = " 보세요", .t0_cs = 0, .t1_cs = 40, .prob = 1},
      {.bytes = "\xEC\x95", .t0_cs = 40, .t1_cs = 45, .prob = 1},
      {.bytes = " \xEC", .t0_cs = 45, .t1_cs = 50, .prob = 1},
  };
  EXPECT_EQ(texts(group_words(tokens, 0)), (std::vector<std::string>{"보세요"}));
}

TEST(GroupWordsTest, NoTokensMeansNoWords) { EXPECT_TRUE(group_words({}, kOrigin).empty()); }

}  // namespace
}  // namespace democue
