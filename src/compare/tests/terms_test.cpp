#include "terms.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/speech.h"

namespace democue::compare {
namespace {

constexpr std::int64_t kWordMs = 300;

std::vector<Word> words(std::string_view text) {
  std::vector<Word> out;
  std::int64_t t = 0;
  for (const std::string& w : split_words(text)) {
    out.push_back({.text = w, .t_start_ms = t, .t_end_ms = t + kWordMs, .prob = 1, .nouns = {}});
    t += kWordMs;
  }
  return out;
}

std::vector<std::string> terms(std::string_view text) {
  std::vector<std::string> out;
  for (const Term& t : content_terms(words(text))) {
    out.push_back(to_utf8(t.norm));
  }
  return out;
}

// design.md 7.6 example: the narration of requirement example 1.
TEST(TermsTest, ArrivalNarrationKeepsTheThreeContentWords) {
  EXPECT_EQ(terms("도착 후에는 점수만 남기지 않습니다"),
            (std::vector<std::string>{"도착", "점수", "남기"}));
}

TEST(TermsTest, ParticlesAreStrippedAndPredicatesDropped) {
  EXPECT_EQ(
      terms("서울숲을 고르면 도착 예정 시간과 남은 거리, 배터리 충전 상태를 한눈에 보여줘요."),
      (std::vector<std::string>{"서울숲", "도착", "예정", "시간", "남은", "거리", "배터리", "충전",
                                "상태"}));
}

TEST(TermsTest, NumbersStayTermsInTheirUnifiedForm) {
  EXPECT_EQ(terms("급가속이 두 번 감지됐어요."), (std::vector<std::string>{"급가속", "2회"}));
}

// Particles that end like a predicate ending ("에서" like "-서", "보다" like "-다") are stripped,
// not taken for a verb; nouns that end like a predicate stay.
TEST(TermsTest, NounsWithPredicateLikeEndingsStay) {
  EXPECT_EQ(terms("지도에서 목록에서 확인해요"), (std::vector<std::string>{"지도", "목록"}));
  EXPECT_EQ(terms("어제보다 회원에게 보고서 필요"),
            (std::vector<std::string>{"어제", "회원", "보고서", "필요"}));
}

// "-면" follows a vowel or ㄹ ("만들면"; else "-으면") and "-서" follows "-아/어" or "-면", so the
// same ending after another final consonant ends a noun.
TEST(TermsTest, AFinalConsonantBeforeMyeonOrSeoMarksANoun) {
  EXPECT_EQ(terms("측면 주문서 만들면 보면서 있어서"),
            (std::vector<std::string>{"측면", "주문서"}));
}

TEST(TermsTest, ANumberJoinsOnlyACounterAfterIt) {
  EXPECT_EQ(terms("모두 3 건이 남았어요"), (std::vector<std::string>{"모두", "3건"}));
  EXPECT_EQ(terms("3 있어요"), (std::vector<std::string>{"3"}));
  EXPECT_EQ(terms("3 시작"), (std::vector<std::string>{"3", "시작"}));
}

TEST(TermsTest, TermsKeepTheTimeTheyWereHeard) {
  const std::vector<Term> t = content_terms(words("지금 속도를 보세요"));
  ASSERT_EQ(t.size(), 1U);
  EXPECT_EQ(to_utf8(t.at(0).norm), "속도");
  EXPECT_EQ(t.at(0).t_start_ms, kWordMs);
  EXPECT_EQ(t.at(0).t_end_ms, 2 * kWordMs);
}

}  // namespace
}  // namespace democue::compare
