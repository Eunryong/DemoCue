#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace democue::test {

// The sentences the tests hear, split into words as whisper splits them.
inline constexpr auto kHeardSentences = std::to_array<std::string_view>({
    "도착 후에는 점수만 남기지 않습니다",
    "급가속이 두 번 감지됐어요",
    "급가속 알림이 떠요",
    "남산 경로를 안내해요",
    "쉼터를 추천해 드려요",
    "급제동이 2회 감지됐어요",
    "검색창에 목적지를 입력해요. 추천 경로가 바로 나와요.",
    "설정 화면 밝기를",
    "급가속 감지",
    "서울숲 배터리 시간 상태 충전 거리",
    "도착 점수",
    "도착했어요",
    "점수 기록은 남기지 않습니다",
    "네 좋습니다",
    "배터리는 부족합니다",
    "도착 5분",
    "지도에서 서울숲 가는 길을 보여줘요",
    "정차 화면에서는 최근 이벤트와 영역별 점수를 볼 수 있습니다",
    "정차 화면에서는 최근 이벤트와 영역별 기록, 음성 안내를 보고 운전 습관 변화의 가능성도 "
    "확인합니다",
});

struct TaggedWord {
  std::string_view text;
  std::string_view noun;
};

// The noun Kiwi 0.25.0 tags in each word of kHeardSentences that has one (kiwi_tagger_test checks
// this against Kiwi where its model is present), so tests without the model hear words as
// democued logs them.
inline constexpr auto kKiwiNouns = std::to_array<TaggedWord>({
    {.text = "도착", .noun = "도착"},       {.text = "후에는", .noun = "후"},
    {.text = "점수만", .noun = "점수"},     {.text = "급가속이", .noun = "가속"},
    {.text = "감지됐어요", .noun = "감지"}, {.text = "급가속", .noun = "가속"},
    {.text = "알림이", .noun = "알림"},     {.text = "남산", .noun = "남산"},
    {.text = "경로를", .noun = "경로"},     {.text = "안내해요", .noun = "안내"},
    {.text = "쉼터를", .noun = "쉼터"},     {.text = "추천해", .noun = "추천"},
    {.text = "급제동이", .noun = "급제동"}, {.text = "검색창에", .noun = "검색창"},
    {.text = "목적지를", .noun = "목적지"}, {.text = "입력해요.", .noun = "입력"},
    {.text = "추천", .noun = "추천"},       {.text = "경로가", .noun = "경로"},
    {.text = "설정", .noun = "설정"},       {.text = "화면", .noun = "화면"},
    {.text = "밝기를", .noun = "밝기"},     {.text = "감지", .noun = "감지"},
    {.text = "서울숲", .noun = "서울숲"},   {.text = "배터리", .noun = "배터리"},
    {.text = "시간", .noun = "시간"},       {.text = "상태", .noun = "상태"},
    {.text = "충전", .noun = "충전"},       {.text = "거리", .noun = "거리"},
    {.text = "점수", .noun = "점수"},       {.text = "도착했어요", .noun = "도착"},
    {.text = "기록은", .noun = "기록"},     {.text = "배터리는", .noun = "배터리"},
    {.text = "부족합니다", .noun = "부족"}, {.text = "지도에서", .noun = "지도"},
    {.text = "길을", .noun = "길"},         {.text = "정차", .noun = "정차"},
    {.text = "화면에서는", .noun = "화면"}, {.text = "이벤트와", .noun = "이벤트"},
    {.text = "영역별", .noun = "영역"},     {.text = "점수를", .noun = "점수"},
    {.text = "기록,", .noun = "기록"},      {.text = "음성", .noun = "음성"},
    {.text = "안내를", .noun = "안내"},     {.text = "운전", .noun = "운전"},
    {.text = "습관", .noun = "습관"},       {.text = "변화의", .noun = "변화"},
    {.text = "가능성도", .noun = "가능"},   {.text = "확인합니다", .noun = "확인"},
});

// The nouns of one heard word per kKiwiNouns: none for a word it does not list.
inline std::vector<std::string> kiwi_nouns(std::string_view word) {
  const auto* tagged = std::ranges::find(kKiwiNouns, word, &TaggedWord::text);
  if (tagged == kKiwiNouns.end()) {
    return {};
  }
  return {std::string(tagged->noun)};
}

}  // namespace democue::test
