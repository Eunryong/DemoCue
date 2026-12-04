#include "terms.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "democue/compare/normalize.h"
#include "democue/speech.h"
#include "democue_test/kiwi_morphs.h"

namespace democue::compare {
namespace {

constexpr std::int64_t kWordMs = 300;

// The words of `text` back to back, with the morphemes Kiwi finds in them.
std::vector<Word> words(std::string_view text) {
  std::vector<Word> out;
  std::int64_t t = 0;
  for (const std::string& w : split_words(text)) {
    out.push_back({
        .text = w,
        .t_start_ms = t,
        .t_end_ms = t + kWordMs,
        .prob = 1,
        .morphs = democue::test::kiwi_morphs(w),
    });
    t += kWordMs;
  }
  return out;
}

std::vector<std::string> terms(const std::vector<Word>& heard) {
  std::vector<std::string> out;
  for (const Term& t : content_terms(heard)) {
    out.push_back(to_utf8(t.norm));
  }
  return out;
}

std::vector<std::string> terms(std::string_view text) { return terms(words(text)); }

// design.md 7.6 example: the narration of requirement example 1. "남기지" ends in the connective
// ending 지, not a particle, so it stays whole.
TEST(TermsTest, ArrivalNarrationKeepsItsContentWords) {
  EXPECT_EQ(terms("도착 후에는 점수만 남기지 않습니다"),
            (std::vector<std::string>{"도착", "점수", "남기지"}));
}

// Every particle Kiwi finds at the end of a word goes, however many, and the word keeps the rest
// as spoken, suffixes included.
TEST(TermsTest, ParticlesAreCutWhereKiwiFindsThem) {
  EXPECT_EQ(terms("담당자별로 진행률과 위치에서만 확인해요"),
            (std::vector<std::string>{"담당자별", "진행률", "위치"}));
}

// A particle table guesses "과는" in "결과는" and keeps "팀의" whole to leave two syllables; Kiwi
// finds 결과 + 는 and 팀 + 의, and one syllable is too short a term (7.6).
TEST(TermsTest, ParticlesAreTheOnesKiwiFinds) {
  EXPECT_EQ(terms("생성 결과는 팀의 일을 정리했어요"), (std::vector<std::string>{"생성", "결과"}));
}

// Kiwi gives a particle fused into the noun's last syllable a span inside that syllable ("얘긴" =
// 얘기 + ㄴ); the syllable stays.
TEST(TermsTest, AParticleFusedIntoASyllableLeavesItWhole) {
  EXPECT_EQ(terms("그 얘긴"), std::vector<std::string>{"얘긴"});
}

// Particles that end like a predicate ending ("에서" like "-서", "보다" like "-다") are cut, not
// taken for a verb; nouns that end like a predicate stay.
TEST(TermsTest, NounsWithPredicateLikeEndingsStay) {
  EXPECT_EQ(terms("지도에서 확인해요"), std::vector<std::string>{"지도"});
  EXPECT_EQ(terms("어제보다 회원에게 보고서 필요"),
            (std::vector<std::string>{"어제", "회원", "보고서", "필요"}));
}

// "-면" follows a vowel or ㄹ ("만들면"; else "-으면") and "-서" follows "-아/어" or "-면", so the
// same ending after another final consonant ends a noun.
TEST(TermsTest, AFinalConsonantBeforeMyeonOrSeoMarksANoun) {
  EXPECT_EQ(terms("측면 주문서 만들면 보면서 있어서"),
            (std::vector<std::string>{"측면", "주문서"}));
}

TEST(TermsTest, EachTermIsNormalized) {
  EXPECT_EQ(terms("API를 넣고 매출추이를 \"대시보드\"에서 봐요"),
            (std::vector<std::string>{"api", "매출추이", "대시보드"}));
}

// One syllable matches too much of the screen as a substring (7.6).
TEST(TermsTest, OneCharacterTermsAreLeftOut) {
  EXPECT_EQ(terms("전에는 키를 넣어요"), std::vector<std::string>{});
}

// Logs from before Kiwi tagging carry no morphemes, and nothing is guessed from the text.
TEST(TermsTest, AWordWithoutMorphemesGivesNoTerm) {
  std::vector<Word> heard = words("배터리 3");
  for (Word& w : heard) {
    w.morphs.clear();
  }
  EXPECT_EQ(terms(heard), std::vector<std::string>{});
}

TEST(TermsTest, NumbersStayTermsInTheirUnifiedForm) {
  EXPECT_EQ(terms("급가속이 두 번 감지됐어요"), (std::vector<std::string>{"급가속", "2회"}));
}

TEST(TermsTest, AWordWithDigitsIsOneTermWithoutItsParticle) {
  EXPECT_EQ(terms("3회차를 열어요"), std::vector<std::string>{"3회차"});
}

TEST(TermsTest, ANumberJoinsOnlyACounterAfterIt) {
  EXPECT_EQ(terms("모두 3 건이 남았어요"), (std::vector<std::string>{"모두", "3건"}));
  EXPECT_EQ(terms("3 있어요"), std::vector<std::string>{"3"});
  EXPECT_EQ(terms("3 시작"), (std::vector<std::string>{"3", "시작"}));
}

// Kiwi tags English only as SL: function words and light verbs go, a clitic after an apostrophe
// is cut ("condition's", "There's"), and a number word is written in digits.
TEST(TermsTest, EnglishKeepsItsContentWords) {
  EXPECT_EQ(terms("The condition's true, so coins goes up to seven."),
            (std::vector<std::string>{"condition", "true", "coins", "up", "7"}));
  EXPECT_EQ(terms("There's a path that loops back to the condition now."),
            (std::vector<std::string>{"path", "loops", "back", "condition"}));
  EXPECT_EQ(terms("Now, I'll allocate 16 bytes with malloc."),
            (std::vector<std::string>{"allocate", "16", "bytes", "malloc"}));
}

TEST(TermsTest, TermsKeepTheTimeTheirWordWasHeard) {
  const std::vector<Term> t = content_terms(words("지금 충전소의 속도를 보세요"));
  ASSERT_EQ(t.size(), 2U);
  EXPECT_EQ(to_utf8(t.at(0).norm), "충전소");
  EXPECT_EQ(t.at(0).t_start_ms, kWordMs);
  EXPECT_EQ(t.at(0).t_end_ms, 2 * kWordMs);
  EXPECT_EQ(t.at(1).t_start_ms, 2 * kWordMs);
}

}  // namespace
}  // namespace democue::compare
