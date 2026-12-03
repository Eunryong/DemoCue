#include <gtest/gtest.h>

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/morphs.h"
#include "democue/speech.h"
#include "democue_test/kiwi_morphs.h"

namespace democue {
namespace {

constexpr std::int64_t kWordMs = 300;

const KiwiTagger& tagger() {
  static const KiwiTagger kiwi(DEMOCUE_KIWI_MODEL);
  return kiwi;
}

std::vector<Word> words_of(const std::vector<std::string>& texts) {
  std::vector<Word> words;
  words.reserve(texts.size());
  std::int64_t t = 0;
  for (const std::string& text : texts) {
    words.push_back(
        {.text = text, .t_start_ms = t, .t_end_ms = t + kWordMs, .prob = 1, .morphs = {}});
    t += kWordMs;
  }
  return words;
}

// Each word's morphemes as "form/tag/begin/end", as whisper's words would carry them.
std::vector<std::string> tagged(const std::vector<std::string>& texts) {
  std::vector<Word> words = words_of(texts);
  tagger().tag(words);
  std::vector<std::string> out;
  out.reserve(words.size());
  for (const Word& w : words) {
    std::string line;
    for (const Morph& m : w.morphs) {
      line += std::format("{}{}/{}/{}/{}", line.empty() ? "" : " ", m.form, m.tag, m.begin, m.end);
    }
    out.push_back(line);
  }
  return out;
}

using Lines = std::vector<std::string>;

TEST(KiwiTaggerTest, EachWordGetsItsMorphemesWithTheirSpans) {
  EXPECT_EQ(tagged({"저장", "버튼을", "누르면", "대시보드에서", "볼", "수", "있어요."}),
            (Lines{"저장/NNG/0/2", "버튼/NNG/0/2 을/JKO/2/3", "누르/VV/0/2 면/EC/2/3",
                   "대시보드/NNP/0/4 에서/JKB/4/6", "보/VV/0/1 ᆯ/ETM/0/1", "수/NNB/0/1",
                   "있/VA/0/1 어요/EF/1/3 ./SF/3/4"}));
}

// whisper's words can keep a leading space or carry quotes and commas; spans count the word's own
// text, space included.
TEST(KiwiTaggerTest, PunctuationAndSpacesStayWithTheirWord) {
  EXPECT_EQ(tagged({"\"도착", " 예정\"", "시간,"}),
            (Lines{"\"/SSO/0/1 도착/NNG/1/3", "예정/NNG/1/3 \"/SSC/3/4", "시간/NNG/0/2 ,/SP/2/3"}));
}

// Kiwi counts UTF-16 units, two for a character above the BMP; spans count code points.
TEST(KiwiTaggerTest, SpansCountCodePointsAboveTheBmpOnce) {
  EXPECT_EQ(tagged({"\U0001F600배터리를", "확인해요"}),
            (Lines{"\U0001F600/W_EMOJI/0/1 배터리/NNG/1/4 를/JKO/4/5",
                   "확인/NNG/0/2 하/XSV/2/3 어요/EF/2/4"}));
}

TEST(KiwiTaggerTest, TaggingAgainReplacesTheMorphemes) {
  std::vector<Word> words = words_of({"배터리"});
  words.at(0).morphs = {{.form = "x", .tag = "NNG", .begin = 0, .end = 1}};
  tagger().tag(words);
  EXPECT_EQ(words.at(0).morphs,
            (std::vector<Morph>{{.form = "배터리", .tag = "NNG", .begin = 0, .end = 3}}));
}

// Tests without the model hear words through democue_test/kiwi_morphs.h; it must say what Kiwi
// says.
TEST(KiwiTaggerTest, TheTestsMorphemeTableIsWhatKiwiTags) {
  for (const std::string_view sentence : test::kHeardSentences) {
    std::vector<Word> words = words_of(compare::split_words(sentence));
    tagger().tag(words);
    for (const Word& w : words) {
      EXPECT_EQ(w.morphs, test::kiwi_morphs(w.text)) << w.text << " in " << sentence;
    }
  }
}

TEST(KiwiTaggerTest, NoWordsIsNothingToTag) {
  std::vector<Word> words;
  tagger().tag(words);
  EXPECT_TRUE(words.empty());
}

}  // namespace
}  // namespace democue
