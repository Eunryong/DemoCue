#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "democue/speech.h"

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
    "API를 넣고 매출추이를 \"대시보드\"에서 봐요",
    "담당자별로 진행률과 위치에서만 확인해요",
    "생성 결과는 팀의 일을 정리했어요",
    "어제보다 회원에게 보고서 필요",
    "측면 주문서 만들면 보면서 있어서",
    "전에는 키를 넣어요",
    "3회차를 열어요",
    "모두 3 건이 남았어요",
    "3 있어요",
    "3 시작",
    "지금 충전소의 속도를 보세요",
    "그 얘긴",
    "8.7km",
    "20분",
    "The condition's true, so coins goes up to seven.",
    "There's a path that loops back to the condition now.",
    "Now, I'll allocate 16 bytes with malloc.",
});

struct TaggedWord {
  std::string_view text;
  std::string_view morphs;  // "form/tag/begin/end" per morpheme, space-separated
};

// The morphemes Kiwi 0.25.0 finds in each word of kHeardSentences (kiwi_tagger_test checks this
// against Kiwi where its model is present), so tests without the model hear words as democued logs
// them.
inline constexpr auto kKiwiMorphs = std::to_array<TaggedWord>({
    {.text = "도착", .morphs = "도착/NNG/0/2"},
    {.text = "후에는", .morphs = "후/NNG/0/1 에/JKB/1/2 는/JX/2/3"},
    {.text = "점수만", .morphs = "점수/NNG/0/2 만/JX/2/3"},
    {.text = "남기지", .morphs = "남기/VV/0/2 지/EC/2/3"},
    {.text = "않습니다", .morphs = "않/VX/0/1 습니다/EF/1/4"},
    {.text = "급가속이", .morphs = "급/XPN/0/1 가속/NNG/1/3 이/JKS/3/4"},
    {.text = "두", .morphs = "두/MM/0/1"},
    {.text = "번", .morphs = "번/NNB/0/1"},
    {.text = "감지됐어요", .morphs = "감지/NNG/0/2 되/XSV/2/3 었/EP/2/3 어요/EF/3/5"},
    {.text = "급가속", .morphs = "급/XPN/0/1 가속/NNG/1/3"},
    {.text = "알림이", .morphs = "알림/NNG/0/2 이/JKS/2/3"},
    {.text = "떠요", .morphs = "뜨/VV/0/1 어요/EF/0/2"},
    {.text = "남산", .morphs = "남산/NNP/0/2"},
    {.text = "경로를", .morphs = "경로/NNG/0/2 를/JKO/2/3"},
    {.text = "안내해요", .morphs = "안내/NNG/0/2 하/XSV/2/3 어요/EF/2/4"},
    {.text = "쉼터를", .morphs = "쉼터/NNG/0/2 를/JKO/2/3"},
    {.text = "추천해", .morphs = "추천/NNG/0/2 하/XSV/2/3 어/EC/2/3"},
    {.text = "드려요", .morphs = "드리/VX/0/2 어요/EF/1/3"},
    {.text = "급제동이", .morphs = "급제동/NNG/0/3 이/JKS/3/4"},
    {.text = "2회", .morphs = "2/SN/0/1 회/NNB/1/2"},
    {.text = "검색창에", .morphs = "검색창/NNG/0/3 에/JKB/3/4"},
    {.text = "목적지를", .morphs = "목적지/NNG/0/3 를/JKO/3/4"},
    {.text = "입력해요.", .morphs = "입력/NNG/0/2 하/XSV/2/3 어요/EF/2/4 ./SF/4/5"},
    {.text = "추천", .morphs = "추천/NNG/0/2"},
    {.text = "경로가", .morphs = "경로/NNG/0/2 가/JKS/2/3"},
    {.text = "바로", .morphs = "바로/MAG/0/2"},
    {.text = "나와요.", .morphs = "나오/VV/0/2 어요/EF/1/3 ./SF/3/4"},
    {.text = "설정", .morphs = "설정/NNG/0/2"},
    {.text = "화면", .morphs = "화면/NNG/0/2"},
    {.text = "밝기를", .morphs = "밝기/NNG/0/2 를/JKO/2/3"},
    {.text = "감지", .morphs = "감지/NNG/0/2"},
    {.text = "서울숲", .morphs = "서울숲/NNP/0/3"},
    {.text = "배터리", .morphs = "배터리/NNG/0/3"},
    {.text = "시간", .morphs = "시간/NNG/0/2"},
    {.text = "상태", .morphs = "상태/NNG/0/2"},
    {.text = "충전", .morphs = "충전/NNG/0/2"},
    {.text = "거리", .morphs = "거리/NNG/0/2"},
    {.text = "점수", .morphs = "점수/NNG/0/2"},
    {.text = "도착했어요", .morphs = "도착/NNG/0/2 하/XSV/2/3 었/EP/2/3 어요/EF/3/5"},
    {.text = "기록은", .morphs = "기록/NNG/0/2 은/JX/2/3"},
    {.text = "네", .morphs = "네/IC/0/1"},
    {.text = "좋습니다", .morphs = "좋/VA/0/1 습니다/EF/1/4"},
    {.text = "배터리는", .morphs = "배터리/NNG/0/3 는/JX/3/4"},
    {.text = "부족합니다", .morphs = "부족/NNG/0/2 하/XSA/2/3 ᆸ니다/EF/2/5"},
    {.text = "5분", .morphs = "5/SN/0/1 분/NNB/1/2"},
    {.text = "지도에서", .morphs = "지도/NNG/0/2 에서/JKB/2/4"},
    {.text = "가는", .morphs = "가/VV/0/1 는/ETM/1/2"},
    {.text = "길을", .morphs = "길/NNG/0/1 을/JKO/1/2"},
    {.text = "보여줘요", .morphs = "보이/VV/0/2 어/EC/1/2 주/VX/2/3 어요/EF/2/4"},
    {.text = "정차", .morphs = "정차/NNG/0/2"},
    {.text = "화면에서는", .morphs = "화면/NNG/0/2 에서/JKB/2/4 는/JX/4/5"},
    {.text = "최근", .morphs = "최근/MAG/0/2"},
    {.text = "이벤트와", .morphs = "이벤트/NNG/0/3 와/JC/3/4"},
    {.text = "영역별", .morphs = "영역/NNG/0/2 별/XSN/2/3"},
    {.text = "점수를", .morphs = "점수/NNG/0/2 를/JKO/2/3"},
    {.text = "볼", .morphs = "보/VV/0/1 ᆯ/ETM/0/1"},
    {.text = "수", .morphs = "수/NNB/0/1"},
    {.text = "있습니다", .morphs = "있/VA/0/1 습니다/EF/1/4"},
    {.text = "기록,", .morphs = "기록/NNG/0/2 ,/SP/2/3"},
    {.text = "음성", .morphs = "음성/NNG/0/2"},
    {.text = "안내를", .morphs = "안내/NNG/0/2 를/JKO/2/3"},
    {.text = "보고", .morphs = "보/VV/0/1 고/EC/1/2"},
    {.text = "운전", .morphs = "운전/NNG/0/2"},
    {.text = "습관", .morphs = "습관/NNG/0/2"},
    {.text = "변화의", .morphs = "변화/NNG/0/2 의/JKG/2/3"},
    {.text = "가능성도", .morphs = "가능/NNG/0/2 성/XSN/2/3 도/JX/3/4"},
    {.text = "확인합니다", .morphs = "확인/NNG/0/2 하/XSV/2/3 ᆸ니다/EF/2/5"},
    {.text = "API를", .morphs = "API/SL/0/3 를/JKO/3/4"},
    {.text = "넣고", .morphs = "넣/VV/0/1 고/EC/1/2"},
    {.text = "매출추이를", .morphs = "매출/NNG/0/2 추이/NNG/2/4 를/JKO/4/5"},
    {.text = "\"대시보드\"에서", .morphs = "\"/SSO/0/1 대시보드/NNP/1/5 \"/SSC/5/6 에서/JKB/6/8"},
    {.text = "봐요", .morphs = "보/VV/0/1 어요/EF/0/2"},
    {.text = "담당자별로", .morphs = "담당자/NNG/0/3 별/XSN/3/4 로/JKB/4/5"},
    {.text = "진행률과", .morphs = "진행/NNG/0/2 률/XSN/2/3 과/JC/3/4"},
    {.text = "위치에서만", .morphs = "위치/NNG/0/2 에서/JKB/2/4 만/JX/4/5"},
    {.text = "확인해요", .morphs = "확인/NNG/0/2 하/XSV/2/3 어요/EF/2/4"},
    {.text = "생성", .morphs = "생성/NNG/0/2"},
    {.text = "결과는", .morphs = "결과/NNG/0/2 는/JX/2/3"},
    {.text = "팀의", .morphs = "팀/NNG/0/1 의/JKG/1/2"},
    {.text = "일을", .morphs = "일/NNG/0/1 을/JKO/1/2"},
    {.text = "정리했어요", .morphs = "정리/NNG/0/2 하/XSV/2/3 었/EP/2/3 어요/EF/3/5"},
    {.text = "어제보다", .morphs = "어제/NNG/0/2 보다/JKB/2/4"},
    {.text = "회원에게", .morphs = "회원/NNG/0/2 에게/JKB/2/4"},
    {.text = "보고서", .morphs = "보고서/NNG/0/3"},
    {.text = "필요", .morphs = "필요/NNG/0/2"},
    {.text = "측면", .morphs = "측면/NNG/0/2"},
    {.text = "주문서", .morphs = "주/NNG/0/1 문서/NNG/1/3"},
    {.text = "만들면", .morphs = "만들/VV/0/2 면/EC/2/3"},
    {.text = "보면서", .morphs = "보/VV/0/1 면서/EC/1/3"},
    {.text = "있어서", .morphs = "있/VA/0/1 어서/EC/1/3"},
    {.text = "전에는", .morphs = "전/NNG/0/1 에/JKB/1/2 는/JX/2/3"},
    {.text = "키를", .morphs = "키/NNG/0/1 를/JKO/1/2"},
    {.text = "넣어요", .morphs = "넣/VV/0/1 어요/EF/1/3"},
    {.text = "3회차를", .morphs = "3/SN/0/1 회/NNB/1/2 차/NNB/2/3 를/JKO/3/4"},
    {.text = "열어요", .morphs = "열/VV/0/1 어요/EF/1/3"},
    {.text = "모두", .morphs = "모두/MAG/0/2"},
    {.text = "3", .morphs = "3/SN/0/1"},
    {.text = "건이", .morphs = "건/NNB/0/1 이/JKS/1/2"},
    {.text = "남았어요", .morphs = "남/VV/0/1 었/EP/1/2 어요/EF/2/4"},
    {.text = "있어요", .morphs = "있/VA/0/1 어요/EF/1/3"},
    {.text = "시작", .morphs = "시작/NNG/0/2"},
    {.text = "지금", .morphs = "지금/MAG/0/2"},
    {.text = "충전소의", .morphs = "충전소/NNG/0/3 의/JKG/3/4"},
    {.text = "속도를", .morphs = "속도/NNG/0/2 를/JKO/2/3"},
    {.text = "보세요", .morphs = "보/VV/0/1 세요/EF/1/3"},
    {.text = "그", .morphs = "그/MM/0/1"},
    {.text = "얘긴", .morphs = "얘기/NNG/0/2 ᆫ/JX/1/2"},
    {.text = "8.7km", .morphs = "8.7/SN/0/3 km/SL/3/5"},
    {.text = "20분", .morphs = "20/SN/0/2 분/NNB/2/3"},
    {.text = "The", .morphs = "The/SL/0/3"},
    {.text = "condition's", .morphs = "condition/SL/0/9 '/SS/9/10 s/SL/10/11"},
    {.text = "true,", .morphs = "true/SL/0/4 ,/SP/4/5"},
    {.text = "so", .morphs = "so/SL/0/2"},
    {.text = "coins", .morphs = "coins/SL/0/5"},
    {.text = "goes", .morphs = "goes/SL/0/4"},
    {.text = "up", .morphs = "up/SL/0/2"},
    {.text = "to", .morphs = "to/SL/0/2"},
    {.text = "seven.", .morphs = "seven./SL/0/6"},
    {.text = "There's", .morphs = "There/SL/0/5 '/SS/5/6 s/SL/6/7"},
    {.text = "a", .morphs = "a/SL/0/1"},
    {.text = "path", .morphs = "path/SL/0/4"},
    {.text = "that", .morphs = "that/SL/0/4"},
    {.text = "loops", .morphs = "loops/SL/0/5"},
    {.text = "back", .morphs = "back/SL/0/4"},
    {.text = "the", .morphs = "the/SL/0/3"},
    {.text = "condition", .morphs = "condition/SL/0/9"},
    {.text = "now.", .morphs = "now./SL/0/4"},
    {.text = "Now,", .morphs = "Now/SL/0/3 ,/SP/3/4"},
    {.text = "I'll", .morphs = "I/SL/0/1 '/SS/1/2 ll/SL/2/4"},
    {.text = "allocate", .morphs = "allocate/SL/0/8"},
    {.text = "16", .morphs = "16/SN/0/2"},
    {.text = "bytes", .morphs = "bytes/SL/0/5"},
    {.text = "with", .morphs = "with/SL/0/4"},
    {.text = "malloc.", .morphs = "malloc/SL/0/6 ./SF/6/7"},
});

// The morphemes of one heard word per kKiwiMorphs: none for a word it does not list.
inline std::vector<Morph> kiwi_morphs(std::string_view word) {
  const auto* tagged = std::ranges::find(kKiwiMorphs, word, &TaggedWord::text);
  if (tagged == kKiwiMorphs.end()) {
    return {};
  }
  std::vector<Morph> out;
  for (const auto part : std::views::split(tagged->morphs, ' ')) {
    std::vector<std::string> fields;
    for (const auto field : std::views::split(part, '/')) {
      fields.emplace_back(field.begin(), field.end());
    }
    out.push_back({
        .form = fields.at(0),
        .tag = fields.at(1),
        .begin = static_cast<std::int32_t>(std::stoi(fields.at(2))),
        .end = static_cast<std::int32_t>(std::stoi(fields.at(3))),
    });
  }
  return out;
}

}  // namespace democue::test
