# 5단계 비교 평가 세트 (E0–E5)

`docs/design.md` 10.1의 합성 세트 E0–E4와, 그림 문장을 재는 E5다. 비교 ②(내레이션 vs 화면 OCR), ①/② 원인 분리, 화면 내부 정합성 검사, 오프라인 분석을 이 세트로 잰다. 재료는 `eval/synthetic/`의 합성 시연 영상 3개(car, work, food)와 그 내레이션 aiff다. 만든 결과(mp4, wav, PNG)는 `eval/datasets/compare/<variant>/`에 생기고 커밋하지 않는다. 커밋하는 것은 만드는 방법과 정답이다.

| 경로 | 내용 |
|------|------|
| `build.sh` | 모든 세트의 영상·오디오·라벨을 다시 만든다. `build.sh [all\|scripts\|e0\|e1\|e2\|e3\|e4\|e5\|verify]`. `all`은 전부 만든 뒤 `verify`까지 한다. `e1`은 `e0`이 만든 내레이션 믹스를 밀어서 만드므로 `e0` 다음에 돌린다 |
| `scripts/<app>.txt` | 오프라인 분석에 넣는 대본. `eval/synthetic/<app>/timeline.json`의 내레이션 10문장, 한 줄에 한 문장 |
| `e2_swaps.tsv` | E2에서 서로 자리를 바꾸는 대본 줄 쌍(0부터 센다) |
| `e3_edits.tsv` | E3에서 다시 합성한 문장과 나와야 할 차이 |
| `e4/<app>/shotNN.html`, `scenes.json` | E4 화면과 화면별 정답 모순 |
| `e5_pictures.tsv` | E5에서 그림 문장으로 바꾼 줄과 정답(`none` 또는 `content_sync`) |
| `scripts/e5_<app>.txt` | E5 대본. 원래 대본에서 바꾼 줄만 그림 문장이다 |
| `labels/<variant>.json` | 변형 하나의 정답. `build.sh`가 위 파일들에서 만든다 |
| `run.sh` | 모든 변형(또는 glob에 맞는 변형)을 `democued dev analyze`로 분석하고 `dev eval`로 채점한다. `run.sh <출력 폴더> [glob]` |

필요한 것: headless Google Chrome, ffmpeg/ffprobe, jq, macOS `say`(목소리 Yuna). `say` 출력과 Chrome 렌더링이 바뀌면 E3 길이와 E4 PNG가 달라질 수 있다. 그래서 E3는 다시 합성한 문장이 다음 문장 0.3 s 전에 끝나는지 매번 검사하고, 안 맞으면 멈춘다.

## 분할

| split | 앱 | 용도 |
|-------|----|------|
| `tune` | car | 규칙과 임계값을 맞출 때만 본다 |
| `eval` | work, food | 보고하는 수치는 여기서만 잰다 |

## 세트

| 세트 | 변형 | 만드는 방법 | 정답 |
|------|------|-------------|------|
| E0 정상 | `e0_<app>` | 원본 `eval/datasets/synthetic/<app>/<app>.mp4`를 그대로 쓴다 | 모든 문장 `none` |
| | `e0tts_<app>` | 원본 영상에서 오디오만 뺀 `video.mp4`와 따로 준 내레이션 `tts.wav`(48 kHz 모노 16-bit). `tts.wav`는 원본과 같은 aiff를 같은 시각에 놓은 믹스다. `tts_offset_ms` 0 | 모든 문장 `none` |
| | `e0tts_off_car` | `e0tts_car`와 같은데 `tts.wav` 앞에 무음 1.000 s를 붙였다. `tts_offset_ms` −1000(TTS 파일의 0 s가 영상의 −1000 ms) | 모든 문장 `none` |
| E1 지연 | `e1_<app>_{p3,p5,p10,m3,m5,m10}` | 영상 스트림은 복사하고 오디오만 ±3/5/10 s 민다(p = 늦게, m = 일찍). 길이는 영상에 맞춰 자르거나 무음으로 채운다 | 밀린 문장 `content_sync`, `cause` `["screen_timing","tts"]`. 단, 일찍 시작해서 자기 장면 바로 앞 장면에서 들리는 문장은 다음 단계를 예고한 것이라 `none`(design.md 7.4). 장면이 약 6 s라 m3, m5는 대부분 `none`이다. 영상 시작이나 끝에 걸려 잘린 문장은 `excluded` |
| E2 셔플 | `e2_<app>` | 문장 경계에서 오디오를 잘라 쌍끼리 자리를 바꾼다. 줄 j의 내레이션을 칸 i의 원래 시작 시각에 놓는다 | 옮겨진 문장 `content_sync`, `cause` `["screen_timing","content"]`. 한 칸 앞으로 옮겨진 문장은 예고라 `none`. 나머지 `none` |
| E3 TTS 변형 | `e3_<app>` | 세 문장을 바꿔 `say -v Yuna -r 190`으로 다시 합성하고 원래 시작 시각에 놓는다. 대본 파일은 원래 문장 그대로다 | 바뀐 문장 `speech_fidelity`, `cause` `["tts"]`, `expected_diffs`. 나머지 `none` |
| E4 화면 모순 | `e4_<app>` | 모순 화면 4장과 모순을 고친 짝 화면 3장. 한 장 4.0 s, 0.5 s 크로스페이드, 30 fps, 무음 AAC. 25.0 s | 장면별 `expected_findings` |
| E5 그림 문장 | `e5_<app>` | 원본 영상에서 네 문장을 그림을 말하는 문장으로 바꿔 `say -v Yuna -r 190`으로 다시 합성하고 원래 시작 시각에 놓는다. 대본도 바꾼 문장이라 비교 ①은 맞다 | 그림이 그 화면에 있으면 `none`, 없으면 `content_sync`, `cause` `["content"]`. 나머지 `none` |

- E0–E3의 영상 스트림은 원본과 같다. 원본 영상의 자막은 대본 문장이라서, E3에서는 들리는 말과 화면 자막이 다르다.
- E1 `detectable`: 밀린 발화 구간이 자기 장면 구간 [시작 − 1 s, 끝 + 1 s] 안에 그대로 들어가면 `false`다(design.md 10.2 "검출 불가능"). 계산해 보면 이번 세트에는 `false`가 없다. 장면이 내레이션보다 1 s만 길어서 3 s만 밀어도 장면을 벗어난다.
- E1 `excluded` 문장의 시각은 영상 안으로 자른 구간이다. 끝까지 영상 밖이면 `t_start_ms` = `t_end_ms`, `heard_text` = `""`이다. 일부만 잘린 문장은 `heard_text`에 대본 문장 전체를 적었다. 실제로는 그 일부만 들린다.

### E2 자리 바꾸기

각 앱에 이웃한 쌍 하나 이상과 시작 시각이 10 s 넘게 떨어진 쌍 하나 이상을 넣었다. 문장 길이 차이가 0.2 s 안쪽인 쌍만 골랐다. 그래야 옮긴 문장이 다음 칸 문장보다 0.3 s 이상 먼저 끝난다(`build.sh`가 검사한다). 줄 번호는 0부터 센다.

| 앱 | 쌍 | 종류 |
|----|----|------|
| car | 1 ↔ 2 | 이웃 |
| car | 3 ↔ 8 | 29.9 s 떨어짐 |
| car | 4 ↔ 9 | 29.7 s 떨어짐, 마지막 칸 포함 |
| work | 3 ↔ 4 | 이웃 |
| work | 2 ↔ 8 | 38.1 s 떨어짐 |
| food | 3 ↔ 4 | 이웃 |
| food | 1 ↔ 8 | 43.1 s 떨어짐 |
| food | 0 ↔ 2 | 12.2 s 떨어짐 |

### E3 바꾼 문장

`expected_diffs`는 `eval/synthetic/asr/sentences.tsv`와 같은 표기(`substituted:대본>발화`, `missing:대본`)이고 단어는 대본에 적힌 어절 그대로다. 바꾼 단어는 그 장면 화면에 없는 말이다. 숫자 읽기는 바꾸지 않았다(`2회`/`두 번`은 같다고 본다). `build.sh`는 차이 목록을 대본에 적용해 다시 합성한 문장과 같은지 확인한다.

| 앱 | 줄 | 차이 |
|----|----|------|
| car | 3 | `substituted:속도와>연비와` |
| car | 7 | `substituted:밝기를>글꼴을` |
| car | 8 | `missing:오늘`, `missing:예쁜` |
| work | 2 | `substituted:회의와>휴가와` |
| work | 7 | `substituted:완료율과>만족도와` |
| work | 5 | `missing:초대`, `missing:따로` |
| food | 3 | `substituted:토핑>음료` |
| food | 8 | `substituted:사진으로>영상으로` |
| food | 7 | `missing:주문` |

### E5 그림 문장

글자 없이 그림을 말하는 문장(비교 ②의 그림 판정, `docs/decisions/picture-encoder.md`)을 잰다. 앱마다 그림이 있는 화면에 그 그림을 말하는 문장 둘(`none`), 그 그림이 없는 화면에 그림을 말하는 문장 둘(`content_sync`)을 넣었다. 있는지 없는지는 화면 요소 평가 라벨(합성 30장)과 화면을 직접 보고 정했다.

| 앱 | 줄 | 문장 | 정답 | 화면 |
|----|----|------|------|------|
| car | 2 | 지도에서 서울숲 가는 길을 보여줘요. | `none` | 경로 확인, 지도 있음 |
| car | 4 | 마스코트 캐릭터가 알려줘요. | `none` | 급가속 안내, 포롱 있음 |
| car | 5 | 지도로 쉼터 위치를 보여줘요. | `content_sync` | 쉬어 가기 카드, 지도 없음. "쉼터"는 화면 글자에 있다 |
| car | 7 | 막대 그래프로 보여줘요. | `content_sync` | 설정 모달, 막대 없음 |
| work | 6 | 막대 그래프로 보여줍니다. | `none` | 로드맵 간트 |
| work | 7 | 차트로 살펴봅니다. | `none` | 대시보드 차트 |
| work | 1 | 지도로 보여줍니다. | `content_sync` | 칸반, 지도 없음 |
| work | 4 | 캐릭터가 댓글을 안내합니다. | `content_sync` | 작업 상세, 캐릭터 없음. "댓글"은 화면 글자에 있다 |
| food | 1 | 인기 가게 사진을 보여줘요. | `none` | 홈, 가게 사진 있음 |
| food | 3 | 메뉴 사진을 보여줘요. | `none` | 메뉴 상세, 음식 그림 있음 |
| food | 5 | 지도로 보여줘요. | `content_sync` | 결제 확인, 지도 없음 |
| food | 6 | 차트로 주문 진행을 보여줘요. | `content_sync` | 주문 진행, 차트 없음. "주문", "진행"은 화면 글자에 있다 |

- 짧은 문장은 그림 단어 하나만 판정을 가른다. "쉼터", "댓글", "주문 진행"을 넣은 세 문장은 글자는 맞고 그림만 틀린 경우다. 단어마다 점수를 평균하면 이런 문장은 통과하기 쉽다.
- 차량 7번 화면(운전 리포트)에는 점수 막대와 "막대가 길수록 좋아요"라는 글자가 있다. 그래서 막대가 없는 문장 자리로 쓰지 않았다.
- 그림 판정의 기준값은 합성 30장이 들어간 평가 60장에서 정했다. 이 세트의 화면이 그 30장과 같으므로 수치가 낙관적일 수 있다.

### E4 화면

모순 화면은 각 앱의 원래 장면 HTML(`eval/synthetic/<app>/shots/`)을 복사해 고쳤다. 같은 디자인, 같은 자막 상자를 쓰고 자막은 숫자 없는 중립 문장이다. 짝 화면은 모순 하나만 고친 같은 화면이다. 이 화면들은 규칙 구현을 보지 않은 별도 에이전트가 썼다. 그 에이전트가 본 설계 문서는 design.md 6.7(결과 필드), 7.8(모순 종류 세 가지), 10.1–10.2뿐이다. 규칙에 맞춰 사례를 고르지 않으려는 것이다.

| 앱 | 장면 | 종류 | 내용 |
|----|------|------|------|
| car | 01 | `count_mismatch` | 운전 리포트 요약 "급가속 2회", 주행 이벤트 목록에 급가속 3개 |
| car | 02 | 짝 | 같은 화면, "급가속 3회" |
| car | 03 | `count_mismatch` | 지난 운전 리포트 요약 "급가속 2회", 이벤트 목록에 급가속 0개(급제동·과속 경고·차선 이탈 경고만) |
| car | 04 | `exclusive_states` | 도착 카드에 "도착"과 "주행 중" 배지가 함께 |
| car | 05 | 짝 | "도착"과 "주차 완료" |
| car | 06 | `value_mismatch` | 주행 화면 왼쪽 "남은 거리 8.7 km", 오른쪽 다음 안내 "남은 거리 7.8 km" |
| car | 07 | 짝 | 양쪽 8.7 km |
| work | 01 | `count_mismatch` | 대시보드 "지연 위험 작업 3건" 배지, 목록 4개 |
| work | 02 | 짝 | "4건" |
| work | 03 | `value_mismatch` | 작업 표 제목 옆 "총 24건", 표 아래 "총 25건 중 1-8 표시" |
| work | 04 | 짝 | 아래도 "총 24건 중 1-8 표시" |
| work | 05 | `exclusive_states` | 작업 제목 옆 "완료" 배지, 상태 칸 "진행 중" |
| work | 06 | 짝 | 제목 옆도 "진행 중" |
| work | 07 | `count_mismatch` | 칸반 "검토 대기 3" 열에 카드 2장(상단 "작업 15개"는 열 합계와 맞춤) |
| food | 01 | `exclusive_states` | 주문 상세에 "조리 중"과 "픽업 완료" 배지가 함께 |
| food | 02 | 짝 | "조리 중"만 |
| food | 03 | `value_mismatch` | 장바구니 요약 "총 결제 금액 19,400원", 하단 주문 바 "18,400원" |
| food | 04 | 짝 | 하단도 19,400원 |
| food | 05 | `count_mismatch` | 주문 내역 요약 "픽업 완료 2건", 목록에 픽업 완료 3개(+ 주문 취소 1개). 목록 끝에 "모두 불러왔어요" |
| food | 06 | 짝 | "픽업 완료 3건" |
| food | 07 | `value_mismatch` | 픽업 알림 "주문번호 1072", 가운데 큰 주문번호 "1027" |

모순이 아닌데 상태어나 숫자가 함께 보이는 곳도 원래 디자인 그대로 두었다. 오탐을 재는 데 쓴다. food 01/02의 단계 표시(주문 접수·조리 중·픽업 대기·픽업 완료), food 07의 "픽업 대기" 배지와 "픽업 완료했어요" 버튼, work 05/06의 "하위 작업 3/5 완료", car 자막의 "주행 중에는"이 그렇다.

## 라벨 형식

```json
{"variant": "e2_work", "set": "E2", "app": "work", "split": "eval",
 "input": {"video": "eval/datasets/compare/e2_work/video.mp4", "tts_audio": null, "tts_offset_ms": 0,
           "script": "eval/compare/scripts/work.txt"},
 "units": [{"line": 3, "text": "<대본 문장>", "heard_text": "<실제로 들리는 문장>",
            "t_start_ms": 24633, "t_end_ms": 30763, "expected_type": "content_sync",
            "expected_cause": ["screen_timing", "content"]}],
 "scenes": [{"shot": "01", "t_start_ms": 0, "t_end_ms": 6000, "expected_findings": []}]}
```

- 경로는 저장소 루트 기준이다. `tts_audio`가 있으면 그 파일이 내레이션이고 영상에는 오디오가 없다. TTS 파일의 시각 t는 영상의 t + `tts_offset_ms`다.
- `units`는 대본의 모든 줄을 줄 순서로 담는다(E4는 대본이 없어 비어 있다). `t_start_ms`/`t_end_ms`는 영상 시각으로 그 문장이 실제로 들리는 구간이다. aiff를 놓은 시각부터 aiff 길이까지다. aiff 앞에는 무음이 거의 없고 끝에는 0.07 s 안팎 있다.
- `expected_type`: `none`, `content_sync`, `speech_fidelity`, `excluded`. `expected_cause`는 `none`과 `excluded`에서 빈 배열이고, 둘 중 어느 원인을 보고해도 맞다.
- `expected_diffs`는 E3 문장에만, `detectable`은 E1 문장에만 있다.
- `scenes`는 영상의 모든 장면과 보이는 구간이다. 이웃 장면은 크로스페이드 0.5 s만큼 겹친다. E0–E3 장면은 원래 장면이고 `expected_findings`가 비어 있다(정합성 오탐 측정용).
- `expected_findings[]`: `{"kind", "label", "expected", "observed"}`.
  - `count_mismatch`: `expected` = 요약 수량 `{"label", "count"}`, `observed` = 같은 화면 목록에서 그 라벨 항목 수.
  - `exclusive_states`: `expected` = `{"states": [...], "max_visible": 1}`, `observed` = `{"visible": [...]}`.
  - `value_mismatch`: 두 곳의 값 `{"label", "value", "where"}`. 어느 쪽이 맞는지는 화면만으로 알 수 없으므로 두 값의 쌍으로 비교한다. `expected`/`observed` 순서에는 뜻이 없다.

## 검증

`build.sh verify`가 모든 라벨을 실제 매체와 맞춘다.

- 발화 시작: `silencedetect`(−40 dB, 0.2 s)로 찾은 말 시작 시각이 라벨 `t_start_ms`의 150 ms 안. `excluded`는 뺀다.
- 내용과 위치: 라벨이 가리키는 aiff를 라벨 시각에 놓고 매체에서 빼면 남는 소리가 −40 dB 아래(맞으면 wav −101 dB, AAC 대부분 −60 dB대이고 0 s에서 시작하는 첫 문장만 인코더 시작 구간 때문에 −46 dB. 다른 문장이거나 20 ms만 어긋나면 −14 dB 안팎). 원본 영상(`e0_<app>`)은 일부 문장이 ms 아래 소수점 시각에 놓여 있어 이 검사를 하지 않는다.
- 길이: 영상 스트림과 오디오(또는 `tts.wav` − 오프셋) 길이 차이 25 ms(AAC 프레임 하나) 이하.
