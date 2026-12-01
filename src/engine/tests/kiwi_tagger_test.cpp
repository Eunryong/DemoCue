#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "democue/nouns.h"
#include "democue/speech.h"

namespace democue {
namespace {

constexpr std::int64_t kWordMs = 300;

const KiwiTagger& tagger() {
  static const KiwiTagger kiwi(DEMOCUE_KIWI_MODEL);
  return kiwi;
}

// The nouns of each word, as whisper's words would carry them.
std::vector<std::vector<std::string>> nouns(const std::vector<std::string>& texts) {
  std::vector<Word> words;
  words.reserve(texts.size());
  std::int64_t t = 0;
  for (const std::string& text : texts) {
    words.push_back(
        {.text = text, .t_start_ms = t, .t_end_ms = t + kWordMs, .prob = 1, .nouns = {}});
    t += kWordMs;
  }
  tagger().tag(words);
  std::vector<std::vector<std::string>> out;
  out.reserve(words.size());
  for (const Word& w : words) {
    out.push_back(w.nouns);
  }
  return out;
}

using Nouns = std::vector<std::vector<std::string>>;

TEST(KiwiTaggerTest, ParticlesAndEndingsAreLeftOut) {
  EXPECT_EQ(
      nouns({"저장", "버튼을", "누르면", "대시보드에서", "매출", "추이를", "볼", "수", "있어요."}),
      (Nouns{{"저장"}, {"버튼"}, {}, {"대시보드"}, {"매출"}, {"추이"}, {}, {}, {}}));
}

TEST(KiwiTaggerTest, ARunOfNounsInOneWordIsOneNoun) {
  EXPECT_EQ(nouns({"매출추이를", "보여줘요"}), (Nouns{{"매출추이"}, {}}));
}

TEST(KiwiTaggerTest, ForeignLettersAreNouns) {
  EXPECT_EQ(nouns({"API", "키를", "넣어요"}), (Nouns{{"API"}, {"키"}, {}}));
}

// whisper's words can keep a leading space or carry quotes and commas.
TEST(KiwiTaggerTest, PunctuationAndSpacesStayWithTheirWord) {
  EXPECT_EQ(nouns({"\"도착", " 예정\"", "시간,", "남은", "거리."}),
            (Nouns{{"도착"}, {"예정"}, {"시간"}, {}, {"거리"}}));
}

TEST(KiwiTaggerTest, TaggingAgainReplacesTheNouns) {
  std::vector<Word> words{
      {.text = "배터리", .t_start_ms = 0, .t_end_ms = kWordMs, .prob = 1, .nouns = {"x", "y"}},
  };
  tagger().tag(words);
  EXPECT_EQ(words.at(0).nouns, std::vector<std::string>{"배터리"});
}

TEST(KiwiTaggerTest, NoWordsIsNothingToTag) {
  std::vector<Word> words;
  tagger().tag(words);
  EXPECT_TRUE(words.empty());
}

}  // namespace
}  // namespace democue
