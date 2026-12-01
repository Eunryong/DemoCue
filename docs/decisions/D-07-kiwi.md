# 내용어 추출: 형태소 분석기 Kiwi (D-7)

결정일: 2026-12-01. 결정자: 프로젝트 소유자. 측정일: 2026-12-01.

## 결정

- 비교 ②의 내용어(design.md 7.3)를 형태소 분석기 Kiwi의 품사 태그로 고른다. 일반 명사(NNG), 고유 명사(NNP), 외국어(SL), 한자(SH)만 쓴다. 의존 명사(NNB)와 수사(NR, SN)는 쓰지 않는다.
- 한 단어 안에서 이어진 명사 형태소는 하나로 붙인다("매출추이를" → 매출추이).
- 지금까지 쓰던 짐작 규칙은 지웠다: 서술어 어미 목록, 어미처럼 끝나는 명사 목록, 받침으로 서술어를 가리는 규칙, 불용어 목록. 소유자는 규칙을 더 덧대지 않기로 했다.
- 숫자 경로는 그대로다. 정규화 뒤 숫자를 담은 단어는 조사 하나를 떼고 내용어로 둔다("두 번" → "2회"). 한 글자 내용어를 버리는 규칙(`kMinTermChars`)도 그대로다.

## 어디서 태깅하나 (R-14)

- 데몬이 분석 시점에 태깅한다. T5가 final 발화를 세션 로그에 쓰기 전에 단어마다 `nouns`를 채운다. partial은 태깅하지 않는다. 읽는 곳이 없다.
- `utterances.jsonl`의 단어 객체에 `"nouns":[...]`가 생겼다. `democue report`는 이 필드만 읽는다.
- CLI는 Kiwi를 링크하지 않는다. `src/cli/CMakeLists.txt`의 링크 검사가 `kiwi`도 막는다.
- `nouns`가 없는 옛 로그의 단어는 내용어를 내지 않는다. 짐작으로 채우지 않는다. 옛 로그는 `democued dev nouns --log-dir <폴더> --kiwi <모델 폴더>`로 다시 태깅한다. 이 명령은 `utterances.jsonl`을 제자리에서 고치므로 복사본에 돌린다. ASR 결과는 그대로 두고 Kiwi의 영향만 따로 볼 수 있다.
- `decode_ms`는 태깅 전에 잰다. whisper만의 시간으로 남는다.

## Kiwi

- 버전 0.25.0, `github.com/bab2min/Kiwi`. 라이선스는 Apache-2.0이다(LGPL 아님). 모델도 같은 라이선스로 배포된다(NOTICE).
- vcpkg에 없다. 오버레이 포트 `ports/kiwi/`가 v0.25.0 태그와 그 태그가 고정한 서브모듈 커밋(mimalloc, cpp-btree, cpuinfo, json, streamvbyte, eigen)을 받아 정적 라이브러리 `kiwi_static`만 빌드한다. CLI, 평가기, 모델 빌더, 테스트는 끈다.
- release로만 빌드하고 debug 레이아웃에도 같은 파일을 둔다. debug Kiwi(최적화 없는 Eigen)는 모델 로드가 너무 느리다. C API(`kiwi/capi.h`)만 쓰므로 C++ 타입이 라이브러리 경계를 넘지 않는다. C++ API는 Kiwi를 `KIWI_USE_MIMALLOC`으로 빌드했을 때 공개 헤더의 컨테이너 타입이 바뀌므로 쓰지 않는다.
- 분석 옵션은 Kiwi C++ `AnalyzeOption`의 기본값과 같다(`KIWI_MATCH_ALL_WITH_NORMALIZING | KIWI_MATCH_OOV_CHR_MODEL`, 표준어). 모델 종류는 기본값(폴더에 있는 CoNg 모델)이다. 스레드는 1개다. 한 번에 한 발화만 분석한다.
- 단어와 형태소는 UTF-16 위치로 잇는다. 단어를 공백 하나로 이어 한 번 분석하고, 형태소의 시작 위치가 든 단어에 붙인다. whisper 단어가 앞 공백이나 따옴표·쉼표를 달고 있어도 자기 단어에 붙는다(`kiwi_tagger_test`).

## 모델

- 릴리스 자산 `kiwi_model_v0.25.0_base.tgz`(88 MB, sha256 `2b32096c…`)의 `models/cong/base/` 파일 10개다. 풀면 104 MB다. 저장소의 `models/`는 Git LFS 포인터라 쓸 수 없다.
- 위치는 `<모델 폴더>/kiwi/`다. 모델 폴더는 기존 순서로 찾는다(`--model-dir`, `$DEMOCUE_MODEL_DIR`, 설치된 `democued` 옆 `../share/democue/models`, 빌드 때의 소스 `models/`). `scripts/fetch_models.sh`가 받아서 `models/kiwi/`에 푼다.
- 세션마다 whisper와 함께 로드한다. 폴더가 없으면 `start`와 `analyze`는 `MODEL_LOAD_FAILED`다. `dev analyze`는 `--kiwi <폴더>`를 받는다.
- `dev run`은 Kiwi를 로드하지 않는다. 그 로그의 단어에는 `nouns`가 비어 있다. 필요하면 `dev nouns`로 태깅한다.

## 측정

- 기기: Apple M5 Pro, macOS, `cmake --preset release`. 측정 중 load average는 7 안팎이었다(다른 작업이 돌고 있었다).
- 메모리: `democued dev analyze`로 `eval/datasets/synthetic/car/car.mp4`(60.6초, 대본 포함, speed=max)를 두 번씩 돌린 최대 RSS(`/usr/bin/time -l`)다.

| 빌드 | 1회 | 2회 |
|------|-----|-----|
| Kiwi 전(d35f76b) | 1,745 MiB | 1,732 MiB |
| Kiwi 후 | 2,208 MiB | 2,201 MiB |

  - 약 470 MiB 늘었다. Kiwi만 로드하는 프로세스(`dev nouns`)의 최대 RSS는 576 MiB이고, 모델을 로드하지 않는 `democued` 프로세스는 13 MiB다. 디스크의 104 MB보다 큰 이유는 Kiwi가 사전과 언어 모델을 메모리 안 구조로 펼치기 때문으로 본다(추정, 나눠 재지 않았다).
  - 같은 영상의 리포트 요약(점검 10개, `content_sync` 문제 2개)은 두 빌드가 같았다.
- 로드 시간: `dev nouns` 전체가 0.69~0.70초였다(final 300개 태깅 약 0.06초 포함). 세션 시작의 `warmup_ms`도 그만큼 늘 것으로 본다(추정, `start`로 재지 않았다).
- 태깅 시간: stage5-final 로그 34개의 final 300개(단어 수 중앙값 12, 최대 24)를 한 파일로 모아 `dev nouns`로 세 번 쟀다. 같은 대본의 변형이라 문장이 겹친다.

| 회차 | p50 | p95 | max |
|------|-----|-----|-----|
| 1 | 0.22 ms | 0.38 ms | 0.97 ms |
| 2 | 0.20 ms | 0.29 ms | 0.52 ms |
| 3 | 0.21 ms | 0.31 ms | 0.75 ms |

  - final 하나에 1 ms가 안 된다. whisper 디코딩(수백 ms)에 비하면 P3 지연에 보이지 않는다.

## 테스트

- 모델을 로드하는 테스트(`democue_kiwi_tests`)는 `models/kiwi/cong.mdl`이 있을 때만 빌드한다. 모델 없는 폴더를 거부하는 테스트는 항상 돈다.
- 모델 없이 도는 테스트는 `test_support/democue_test/kiwi_nouns.h`의 표로 단어에 명사를 붙인다. 이 표는 Kiwi 0.25.0이 테스트 문장에서 찾은 명사이고, `kiwi_tagger_test`가 모델이 있을 때 표와 Kiwi를 대조한다.

## 남은 것 (소유자 판단)

규칙을 덧대지 않고 그대로 둔 Kiwi의 판단이다.

- 접두사가 떨어진다: "급가속"에서 Kiwi는 "급"을 명사로 태깅하지 않아 내용어가 "가속"이다. 화면의 "급가속"에 부분 문자열로 맞기는 한다. Kiwi에는 접두사·접미사를 명사에 붙이는 분석 옵션(`KIWI_MATCH_JOIN_NOUN_PREFIX`, `KIWI_MATCH_JOIN_NOUN_SUFFIX`)이 있다. 켜지 않았다.
- 모르는 고유 명사는 조사까지 명사가 될 수 있다: "길벗과" → 길벗과(NNP).
- 짐작 규칙이 버리던 말이 내용어가 된다: "지금부터" → 지금, "한눈에" → 한눈, "소개합니다" → 소개, "추천해줘요" → 추천. 불용어 목록을 지웠기 때문이다. 34개 영상 평가로 영향을 본 뒤 판단한다.
