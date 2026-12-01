#include "terms.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/speech.h"

namespace democue::compare {
namespace {

constexpr std::int64_t kWordMs = 300;

// A heard word and the nouns Kiwi tagged in it.
struct Tagged {
  std::string text;
  std::vector<std::string> nouns;
};

std::vector<Word> words(const std::vector<Tagged>& tagged) {
  std::vector<Word> out;
  out.reserve(tagged.size());
  std::int64_t t = 0;
  for (const Tagged& w : tagged) {
    out.push_back({
        .text = w.text,
        .t_start_ms = t,
        .t_end_ms = t + kWordMs,
        .prob = 1,
        .nouns = w.nouns,
    });
    t += kWordMs;
  }
  return out;
}

std::vector<std::string> terms(const std::vector<Tagged>& tagged) {
  std::vector<std::string> out;
  for (const Term& t : content_terms(words(tagged))) {
    out.push_back(to_utf8(t.norm));
  }
  return out;
}

// design.md 7.6 example: the narration of requirement example 1, as Kiwi tags it.
TEST(TermsTest, ArrivalNarrationKeepsItsNouns) {
  EXPECT_EQ(terms({
                {.text = "도착", .nouns = {"도착"}},
                {.text = "후에는", .nouns = {"후"}},
                {.text = "점수만", .nouns = {"점수"}},
                {.text = "남기지", .nouns = {}},
                {.text = "않습니다", .nouns = {}},
            }),
            (std::vector<std::string>{"도착", "점수"}));
}

TEST(TermsTest, EachNounIsNormalized) {
  EXPECT_EQ(terms({
                {.text = "API를", .nouns = {"API"}},
                {.text = "매출추이를", .nouns = {"매출추이"}},
                {.text = "\"대시보드\"에서", .nouns = {"대시보드"}},
            }),
            (std::vector<std::string>{"api", "매출추이", "대시보드"}));
}

// One syllable matches too much of the screen as a substring (7.6).
TEST(TermsTest, OneCharacterNounsAreLeftOut) {
  EXPECT_EQ(terms({{.text = "전에는", .nouns = {"전"}}, {.text = "키를", .nouns = {"키"}}}),
            std::vector<std::string>{});
}

// Logs from before Kiwi tagging carry no nouns, and nothing is guessed from the text.
TEST(TermsTest, AWordWithoutNounsGivesNoTerm) {
  EXPECT_EQ(terms({{.text = "배터리", .nouns = {}}, {.text = "상태", .nouns = {}}}),
            std::vector<std::string>{});
}

TEST(TermsTest, NumbersStayTermsInTheirUnifiedForm) {
  EXPECT_EQ(terms({
                {.text = "급가속이", .nouns = {"급가속"}},
                {.text = "두", .nouns = {}},
                {.text = "번", .nouns = {}},
                {.text = "감지됐어요.", .nouns = {"감지"}},
            }),
            (std::vector<std::string>{"급가속", "2회", "감지"}));
}

// A word holding digits takes the number path whatever Kiwi tagged in it.
TEST(TermsTest, AWordWithDigitsIsOneTermWithoutItsParticle) {
  EXPECT_EQ(terms({{.text = "3회차를", .nouns = {"회차"}}}), std::vector<std::string>{"3회차"});
}

TEST(TermsTest, ANumberJoinsOnlyACounterAfterIt) {
  EXPECT_EQ(terms({{.text = "모두", .nouns = {}},
                   {.text = "3", .nouns = {}},
                   {.text = "건이", .nouns = {}}}),
            std::vector<std::string>{"3건"});
  EXPECT_EQ(terms({{.text = "3", .nouns = {}}, {.text = "있어요", .nouns = {}}}),
            std::vector<std::string>{"3"});
  EXPECT_EQ(terms({{.text = "3", .nouns = {}}, {.text = "시작", .nouns = {"시작"}}}),
            (std::vector<std::string>{"3", "시작"}));
}

TEST(TermsTest, TermsKeepTheTimeTheirWordWasHeard) {
  const std::vector<Term> t = content_terms(words({
      {.text = "지금", .nouns = {}},
      {.text = "충전소의", .nouns = {"충전소"}},
      {.text = "속도를", .nouns = {"속도"}},
  }));
  ASSERT_EQ(t.size(), 2U);
  EXPECT_EQ(to_utf8(t.at(0).norm), "충전소");
  EXPECT_EQ(t.at(0).t_start_ms, kWordMs);
  EXPECT_EQ(t.at(0).t_end_ms, 2 * kWordMs);
  EXPECT_EQ(t.at(1).t_start_ms, 2 * kWordMs);
}

TEST(TermsTest, SeveralNounsInOneWordShareItsTime) {
  const std::vector<Term> t =
      content_terms(words({{.text = "출발지와도착지", .nouns = {"출발지", "도착지"}}}));
  ASSERT_EQ(t.size(), 2U);
  EXPECT_EQ(to_utf8(t.at(1).norm), "도착지");
  EXPECT_EQ(t.at(1).t_start_ms, 0);
  EXPECT_EQ(t.at(1).t_end_ms, kWordMs);
}

}  // namespace
}  // namespace democue::compare
