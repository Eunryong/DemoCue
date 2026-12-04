# DemoCue 설계 문서

> LLM 에이전트가 앱을 조작하며 TTS 내레이션으로 데모 영상을 녹화할 때, "지금 말하는 내용과 화면이 일치하는지"를 실시간으로 확인하기 위해 호출하는 도구의 설계 문서.

- 문서 상태: 초안 v0.3 (2026-11-28)
  - v0.2: MCP 서버를 빼고 에이전트 인터페이스를 CLI 명령으로 바꿈(사용자 결정).
  - v0.3: 상주 엔진 데몬과 CLI를 로컬 소켓으로 연결(D-23 확정), Python 계층·pybind11을 없애고 전부 C++로 구현(D-24 확정). 둘 다 사용자 결정.
  - v0.4: 오프라인 분석 모드 추가. 이미 TTS가 합쳐진 완성 영상, 또는 영상 + 별도 TTS 오디오를 사후에 분석해 불일치를 보고한다(사용자 요구, 수정·편집은 하지 않음). `democue analyze` 명령(8.9절), 9.7절, D-27~D-29 추가.
- 저장소: https://github.com/Eunryong/DemoCue
- 표기 규칙
  - **[확정]**: 요구사항에 명시된 내용.
  - **[설계안]**: 요구사항을 만족시키기 위해 이 문서가 제안하는 내용. 각 항목에 이유를 적었다.
  - **[결정 필요 D-n]**: 요구사항에 없어 임의로 정하지 않은 내용. 14장에 선택지와 장단점을 정리했다.
  - 수치 중 "(초안)"이 붙은 값은 1~3단계 측정 후 조정하는 시작값이다.

---

## 목차

1. 개요와 목표, 범위 밖 항목
2. 용어 정의
3. 전체 아키텍처
4. 데이터 흐름과 스레드 구조
5. 컴포넌트별 상세 설계
6. 핵심 데이터 구조
7. 비교·정렬 알고리즘
8. CLI 명령 명세 (에이전트용)
9. 실시간 처리 설계
10. 평가 계획
11. 디렉터리 구조와 빌드 방법
12. 개발 단계와 단계별 완료 기준
13. 위험 요소와 대응
14. 결정 필요 사항

---

## 1. 개요와 목표, 범위 밖 항목

### 1.1 배경

LLM 에이전트가 앱을 직접 조작하고 TTS로 내레이션하면서 데모 영상을 녹화하면 두 종류의 문제가 생긴다.

1. **말과 화면의 불일치**: 내레이션은 "도착 후에는 점수만 남기지 않습니다"인데, 화면은 "정차 중 / 잠깐 멈췄어요 / 아직 미정 가는 길"이 보이는 주행 중 화면이다.
2. **화면 내부 모순**: 같은 화면 안에서 요약에는 "급가속 2회"가 있는데 이벤트 목록에는 급가속 항목이 없다.

에이전트는 자신이 무엇을 말하려 했는지는 알지만, 실제로 어떤 소리가 나갔는지와 그 순간 화면에 무엇이 보였는지는 모른다. DemoCue는 이 두 가지를 관측해서 구조화된 증거로 돌려준다.

### 1.2 목표 [확정]

| # | 목표 | 측정 기준 |
|---|------|-----------|
| G1 | 의도한 말과 실제로 나온 말 비교(비교 ①) | 누락·오독 단어 목록, 의도 대비 지연(ms), 겹침 여부를 반환 |
| G2 | 실제로 나온 말과 그 시간대 화면 비교(비교 ②) | 일치 점수(0~1)와 근거(매칭된 단어, OCR 블록, 장면 번호)를 반환 |
| G3 | 비교 ①과 ②를 분리해 원인(TTS / 화면 전환 타이밍) 구분 | 각 불일치에 `cause` 필드 부여 (7.6절) |
| G4 | 화면 내부 정합성 검사 | 같은 장면 안 수치·목록·상태 문구 모순을 `ConsistencyFinding`으로 반환 |
| G5 | 녹화 후 리포트 | 전체 불일치를 시간순으로 정렬한 JSON |
| G6 | 실시간 응답 | 에이전트 호출 시 새로 계산하지 않고 버퍼에서 즉시 응답 (조회 명령 p95 ≤ 50 ms (초안), CLI 실행부터 출력까지, 9.4절) |
| G7 | 포트폴리오 가치 | C++ 실시간 비전 처리, 멀티스레드 파이프라인, 에이전트 도구 설계를 코드와 측정 로그로 보여 줌 |
| G8 | (2단계) 저장소 근거 확인 | 내레이션의 기능 주장과 UI 문구의 코드 근거를 `파일:줄번호`로 제시 |
| G9 | 사후 분석 | 완성 영상(TTS 포함) 또는 영상 + 별도 TTS 오디오를 입력받아, 실시간 모드와 같은 리포트 JSON을 출력 (`democue analyze`) |

### 1.3 설계 원칙

- **출력 소비자는 LLM이다.** 모든 출력은 JSON이며, 사람용 UI는 만들지 않는다. 이유: 에이전트가 필드 단위로 분기 판단을 할 수 있어야 한다.
- **에이전트는 CLI로 호출한다.** 에이전트가 셸에서 `democue <명령>`을 실행하고 표준 출력의 JSON을 읽는다(사용자 결정, 2026-11-28). 이유: 셸 실행만 있으면 어떤 에이전트 환경에서도 쓸 수 있고, 사람이 같은 명령으로 재현·디버깅할 수 있다.
- **도구는 판단 대신 증거와 1차 점수를 돌려준다.** 도구 내부의 LLM 호출은 최소화한다(1단계에서는 0회). 이유: 호출자가 이미 LLM이므로, 도구 안에서 LLM을 또 부르면 지연과 비용만 늘고 판단 주체가 둘이 된다.
- **녹음된 소리를 기준으로 삼는다.** 이유: 에이전트가 의도한 텍스트와 실제 TTS 출력은 다를 수 있다(오독, 누락, 숫자 읽기 방식).
- **파일 재생과 실시간 캡처는 같은 파이프라인을 탄다.** 이유: 재현 가능한 평가와 디버깅을 위해서다.

### 1.4 범위 밖 항목

| 항목 | 이유 |
|------|------|
| 입 모양과 소리의 기술적 립싱크 | "내용 싱크"만 다룬다(2장 정의). |
| 에이전트 자체(앱 조작 로직, 대본 작성) | DemoCue는 에이전트가 호출하는 도구다. |
| TTS 음성 생성 | 에이전트 쪽 책임이다. TTS 엔진 선택은 녹음 경로에 영향을 주므로 D-3에서 다룬다. |
| 영상 녹화·편집·자동 수정 | 실시간·오프라인 모두 불일치를 보고만 하고 고치지 않는다(사용자 확인, 2026-11-28). |
| 사람용 대시보드·GUI | 사용자가 LLM이다. |
| MCP 서버 | 에이전트 인터페이스는 CLI다(사용자 결정). |
| 범용 화면 이해(이미지 캡셔닝, VLM) | 요구사항의 기술 구성(OpenCV + OCR)에 없다. 글자 없는 그림을 말한 문장은 글을 생성하지 않는 비전 인코더로만 판정한다(`decisions/picture-encoder.md`, 2026-12-02). |
| (1단계) 저장소 RAG 비교 | 2단계, 우선순위 낮음. 인터페이스 자리만 잡아 둔다. |

---

## 2. 용어 정의

| 용어 | 정의 |
|------|------|
| 세션(Session) | `democue start`부터 `democue stop`까지 한 번의 캡처·처리 단위. 하나의 세션 시계를 가진다. |
| 실시간 모드 | 에이전트가 녹화하는 동안 상주 데몬이 화면·소리를 계속 처리하고, 에이전트가 CLI로 조회하는 모드. 입력은 실시간 캡처 또는 실제 속도 파일 재생. |
| 오프라인 분석 모드 | 이미 만들어진 영상을 사후에 처리해 리포트를 만드는 모드(`democue analyze`). 실시간 제약이 없으므로 작업을 버리지 않는다(9.7절). |
| 완성 영상 | TTS 내레이션이 오디오 트랙에 이미 합쳐진 영상 파일. 앱 효과음·배경음이 섞여 있을 수 있다. |
| 별도 TTS 오디오 | 영상과 따로 보관된 TTS 음성 파일. 영상 기준 시작 오프셋과 함께 입력한다. |
| 상주 엔진(데몬) | 세션 동안 백그라운드 프로세스로 캡처·처리를 계속하며 버퍼를 유지하는 엔진. CLI와 로컬 소켓으로 통신한다. |
| 로컬 소켓 | 같은 기기 안 프로세스 간 통신용 소켓(Unix 도메인 소켓 등). 네트워크 포트를 열지 않는다. |
| CLI 명령 | 에이전트가 실행하는 `democue <명령>`. 실행할 때마다 상주 엔진의 버퍼를 조회하고 JSON 한 개를 출력한 뒤 끝난다. |
| 세션 시각 `t_ms` | 세션 시작 시점을 0으로 하는 단조 증가 밀리초(int64). 모든 내부 타임스탬프의 기준. |
| 벽시계 시각 `wall` | ISO 8601 UTC 문자열. 에이전트가 TTS를 시작한 시각처럼 외부에서 들어오는 시각을 받기 위해 사용. |
| 프레임(Frame) | 입력 소스가 내보내는 한 장의 영상과 그 `t_ms`. |
| 장면(Scene) | 장면 전환 검출기가 경계를 나눈 연속 프레임 구간. 단조 증가하는 `scene_id`를 가진다. |
| 안정 장면(Stable scene) | 장면 시작 후 움직임이 임계값 이하로 `stable_ms` 동안 유지된 상태. OCR은 안정 장면에서만 수행한다. |
| 대표 프레임(Keyframe) | 한 장면에서 OCR 대상으로 고른 프레임(안정 구간 중 선명도 최대). |
| 변화 영역(Change region) | 직전 장면 또는 직전 프레임 대비 픽셀 변화가 큰 사각형 영역. |
| 자막 박스(Subtitle box) | 화면 하단 등에 나타나는 자막 형태의 글자 영역. 내레이션 자막이 화면에 찍히는 경우 OCR 비교에서 분리하기 위해 검출한다. |
| 의도 내레이션(Intended narration) | 에이전트가 `democue check`에 전달한 텍스트. |
| 발화(Utterance) | 실제 녹음된 음성에서 VAD와 ASR이 묶은 한 덩어리의 말. 단어 단위 타임스탬프를 가진다. |
| 비교 ① (Speech fidelity) | 의도 내레이션 vs 실제 발화. 내용 차이(누락·오독·삽입)와 타이밍 차이(지연·겹침). |
| 비교 ② (Content sync) | 실제 발화 vs 그 시간대 화면 상태. |
| 내용 싱크 | 말하는 내용과 그 순간 화면에 보이는 내용이 맞는지. 립싱크가 아니다. [확정] |
| 허용 시간 범위(Tolerance window) | 비교 ②에서 발화 시간대 앞뒤로 화면을 함께 보는 범위. 지시 표현("방금 보신 것처럼", "다음으로")에 따라 넓어진다. |
| 비교 대상 아님(Not comparable) | 인트로·팀 소개처럼 화면과 무관한 발화. 비교 ②에서 점수를 매기지 않는다. [확정] |
| 화면 내부 정합성 | 같은 장면 안의 수치·목록·상태 문구가 서로 모순되지 않는지. |
| 1차 점수 | 도구가 계산하는 0~1 일치 점수. 최종 판단은 에이전트가 한다. |
| 백프레셔(Backpressure) | 느린 단계가 밀렸을 때 작업을 버리거나 합치는 정책. |
| 강제 정렬(Forced alignment) | 알고 있는 대본과 음성(또는 ASR 결과)을 단어 단위로 맞추는 방식. |

---

## 3. 전체 아키텍처

### 3.1 계층 구성

| 계층 | 언어 | 책임 | 이유 |
|------|------|------|------|
| C++ 엔진 | C++ (CMake) | 입력, 프레임 처리, OCR, 오디오 캡처, ASR, 대본 정렬, 상태 버퍼, 측정 | 30fps 1080p 처리와 멀티스레드 제어가 필요한 부분이다. [확정] |
| CLI `democue` | C++ | 에이전트용 명령 7개(8장)와 개발용 명령(`dev run/ocr/bench/dump`) | 에이전트 인터페이스(사용자 결정)이자 단독 실행·벤치마크 도구 [확정]. 매 호출 기동 비용이 작아야 하므로 네이티브 바이너리다. |
| 엔진-CLI 연결 | C++ | 로컬 소켓으로 JSON 요청·응답 | 실시간으로 버퍼를 조회하고 대기 명령을 이벤트로 처리하려면 상주 데몬과 소켓 통신이 맞다(사용자 결정, D-23). |
| 비교 계층 | C++ | 장면-발화 정렬(DTW), 1차 점수, 화면 내부 정합성 검사, 리포트 | 전부 C++로 구현한다(사용자 결정, D-24). 한국어 정규화를 한 언어로만 구현하고, 단일 바이너리로 배포하며, CLI 기동 비용을 줄인다. |

초기 요구사항의 Python 계층(pybind11, MCP 서버, Python 정렬·점수)은 사용자 결정으로 모두 제외했다.

### 3.2 컴포넌트 다이어그램

```mermaid
flowchart LR
  subgraph Agent["LLM 에이전트"]
    A1["앱 조작"]
    A2["TTS 재생"]
    A3["셸 명령 실행"]
  end

  CLI["democue CLI<br/>(명령 실행마다 기동·종료)<br/>start / stop / observe / check /<br/>wait-change / wait-speech-end / report"]

  subgraph Daemon["상주 엔진 데몬 (C++)"]
    direction TB
    IPC["요청 처리<br/>(로컬 소켓 서버)"]
    subgraph Cmp["비교 계층"]
      ALN["SceneSpeechAligner<br/>(허용 범위, DTW)"]
      SCR["Scorer<br/>(1차 점수)"]
      CON["ConsistencyChecker<br/>(화면 내부 정합성)"]
      REP["ReportBuilder"]
      RAG["RepoGrounder<br/>(2단계)"]
    end
    subgraph Eng["C++ 처리 파이프라인"]
      direction TB
      VS["VideoSource<br/>(File / Live)"]
      AS["AudioSource<br/>(File / Loopback)"]
      FQ[("FrameQueue")]
      VW["VisionWorker<br/>(장면 전환, 움직임,<br/>변화 영역, 자막 박스)"]
      OQ[("OcrRequestQueue")]
      OW["OcrWorker<br/>(DBNet + PaddleOCR rec)"]
      AR[("AudioRing")]
      SW["AsrWorker<br/>(VAD + whisper.cpp)"]
      FA["ScriptAligner<br/>(강제 정렬)"]
      ST[("StateStore<br/>SceneTimeline / UtteranceLog<br/>/ NarrationIntents")]
      EV["EventBus<br/>(대기 명령 알림)"]
      MT["Metrics"]
    end
  end
  SL[("SessionLog<br/>JSONL 디스크")]

  A3 -- "democue 명령 / JSON 출력" --> CLI
  CLI <-- "로컬 소켓<br/>JSON 요청·응답" --> IPC
  A1 -- "화면" --> VS
  A2 -- "시스템 오디오" --> AS
  IPC --> ALN --> SCR
  IPC --> CON
  IPC <--> ST
  IPC <--> EV
  ALN & CON --> ST
  VS --> FQ --> VW
  VW --> ST
  VW --> OQ --> OW --> ST
  AS --> AR --> SW --> FA --> ST
  ST --> EV
  ST --> SL
  VW & OW & SW --> MT --> SL
  CLI -- "report (엔진 종료 후)" --> REP
  REP --> SL
  REP -.-> RAG
```

### 3.3 아키텍처 핵심 결정

| 결정 | 내용 | 이유 |
|------|------|------|
| 상태 버퍼 중심 | 백그라운드 스레드가 `StateStore`를 계속 채우고, CLI 명령은 조회만 한다. | 요구사항 "새로 계산하지 않고 즉시 응답"을 구조적으로 보장한다. [확정] |
| 단계 분리 + 큐 | 프레임 처리, OCR, 오디오 캡처, ASR을 서로 다른 스레드로 나누고 사이에 유한 큐를 둔다. | 느린 단계가 빠른 단계를 막지 않게 한다. [확정] |
| 입력 추상화 | `VideoSource`/`AudioSource` 인터페이스 아래 파일 재생과 실시간 캡처를 둔다. | 같은 파이프라인으로 반복 평가하기 위해서다. [확정] |
| 실행 모드 두 가지, 파이프라인 하나 | 실시간 모드와 오프라인 분석 모드는 같은 입력 구현체·처리 스레드·비교 계층·리포트를 쓰고, 재생 속도와 백프레셔 정책만 다르다(9.7절). | 사후 분석 결과와 실시간 결과가 같은 기준으로 나와야 하고, 코드를 두 벌 만들지 않기 위해서다. |
| 단일 세션 시계 | 모든 타임스탬프를 세션 시각 `t_ms`로 통일한다. 파일 모드는 미디어 PTS를, 실시간 모드는 단조 시계를 기준으로 한다. | 영상과 음성의 시각을 같은 축에서 비교해야 비교 ②가 성립한다. [설계안] |
| 비교 계층 분리 | 정렬·점수·정합성 검사는 처리 파이프라인과 분리된 C++ 모듈에서 엔진 스냅샷을 받아 계산한다. | 비교 로직은 실시간 경로가 아니라 호출 시점에 수 ms 내로 끝나는 계산이므로 처리 스레드와 섞지 않는다. |
| CLI는 얇게 | CLI는 인자 해석, 엔진에 요청 전달, JSON 출력만 한다. 상태는 상주 엔진과 세션 로그에만 있다. | 매 실행마다 새로 뜨는 프로세스가 상태를 가지면 호출 사이에 일관성이 깨진다. |
| 세션 로그 영속화 | 장면·발화·비교 결과를 JSONL로 디스크에 계속 기록한다. | 메모리 버퍼는 최근 구간만 유지하지만 `democue report`는 세션 전체가 필요하고, 엔진이 끝난 뒤에도 실행할 수 있어야 한다. |

---

## 4. 데이터 흐름과 스레드 구조

### 4.1 스레드 목록 [설계안]

| 스레드 | 개수 | 입력 | 출력 | 주기/트리거 | 이유 |
|--------|------|------|------|-------------|------|
| T1 VideoCapture | 1 | 파일 디코더 또는 캡처 API | `FrameQueue` | 소스 fps(30Hz) | 디코딩·캡처 지연이 처리와 섞이지 않게 분리한다. |
| T2 Vision | 1 | `FrameQueue` | `StateStore`(장면), `OcrRequestQueue` | 프레임마다 | 프레임당 33.3 ms 예산 안에서 끝나는 가벼운 연산만 둔다. |
| T3 OcrWorker | 1 (초안, D-11) | `OcrRequestQueue` | `StateStore`(OCR 결과) | 요청마다 | 가장 느린 단계이므로 독립시킨다. 개수는 측정 후 조정. |
| T4 AudioCapture | 1 (OS 콜백) | 루프백 장치 또는 파일 오디오 | `AudioRing` | 오디오 블록마다(10~20 ms) | 오디오 콜백은 블로킹되면 안 되므로 링 버퍼에 쓰기만 한다. |
| T5 Asr | 1 | `AudioRing` | `StateStore`(발화) | 스텝마다(초안 500 ms) + VAD 발화 종료 시 | whisper.cpp 추론이 오디오 캡처를 막지 않게 한다. |
| T6 Metrics | 1 | 각 스레드의 원자 카운터 | `SessionLog`(metrics.jsonl) | 1 Hz | 측정 기록이 처리 경로에 끼어들지 않게 한다. |
| T7 SessionLogWriter | 1 | 로그 큐 | JSONL 파일 | 이벤트마다 | 디스크 I/O를 처리 스레드에서 뺀다. |
| T8 요청 처리 | 1 (소켓 accept + 요청 처리) | 로컬 소켓의 CLI 요청 | 응답 JSON | 요청마다 | 대기 명령(`wait-change`)이 기다리는 동안 다른 CLI 요청(`observe`)이 막히지 않아야 하므로, 대기 요청은 처리 스레드를 점유하지 않고 EventBus 구독으로 처리한다. |

`ScriptAligner`는 T5 안에서 발화 확정 직후 실행한다. 이유: 정렬 계산량이 작고(대본 문장 하나 대 발화 하나), 별도 스레드를 두면 동기화 비용만 는다.

### 4.2 백그라운드 처리 시퀀스

```mermaid
sequenceDiagram
  autonumber
  participant VS as T1 VideoCapture
  participant FQ as FrameQueue
  participant VW as T2 Vision
  participant OQ as OcrRequestQueue
  participant OW as T3 OcrWorker
  participant AU as T4 AudioCapture
  participant AR as AudioRing
  participant SR as T5 Asr+ScriptAligner
  participant ST as StateStore
  participant EB as EventBus

  loop 매 프레임 (33.3 ms)
    VS->>FQ: push(Frame, t_ms)
    Note over FQ: 가득 차면 가장 오래된 프레임 버림<br/>dropped.capture++
    FQ->>VW: pop()
    VW->>VW: 다운스케일, 프레임 차이, 히스토그램 비교, 움직임
    alt 장면 전환 검출
      VW->>ST: Scene 시작(scene_id+1, t_ms)
      VW->>OQ: 이전 장면의 미처리 요청 취소(superseded)
      ST-->>EB: scene_changed
    else 장면 안정(stable_ms 경과)
      VW->>ST: Scene.stable=true, 변화 영역, 자막 박스
      VW->>OQ: OcrRequest(scene_id, keyframe)
    end
  end

  OQ->>OW: pop() (최신 장면 우선)
  OW->>OW: DBNet 검출 → 박스 정렬 → PaddleOCR 인식
  OW->>ST: Scene.ocr = blocks (ocr_status=ready)
  ST-->>EB: ocr_ready(scene_id)

  loop 매 오디오 블록
    AU->>AR: write(PCM 16 kHz mono)
  end
  loop 매 스텝 (500 ms, 초안)
    SR->>AR: read(최근 윈도우)
    SR->>SR: VAD, whisper.cpp 부분 디코딩
    SR->>ST: Utterance(partial)
  end
  SR->>SR: VAD 발화 종료 검출 → 최종 디코딩
  SR->>SR: 같은 시간대 의도 내레이션과 강제 정렬
  SR->>ST: Utterance(final, words[])
  ST-->>EB: speech_ended(utterance_id)
```

### 4.3 `democue check` 호출 시퀀스

엔진과 CLI는 로컬 소켓으로 JSON 요청 한 개, 응답 한 개를 주고받는다(9.6절).

```mermaid
sequenceDiagram
  autonumber
  participant AG as LLM 에이전트
  participant CLI as democue CLI
  participant RQ as 상주 엔진 요청 처리
  participant ST as StateStore
  participant AL as 비교 계층

  AG->>CLI: democue check --text ... --start ... --end ...
  CLI->>CLI: 인자 해석·검증 (오류면 종료 코드 2)
  CLI->>RQ: 요청 check(text, start, end)
  RQ->>ST: NarrationIntent 저장
  RQ->>ST: 발화 조회 (start-Δ, end+Δ), 이진 탐색
  RQ->>ST: 장면 조회 (허용 범위)
  ST-->>RQ: 스냅샷(복사본)
  RQ->>AL: 비교 ① (의도 vs 발화)
  RQ->>AL: 비교 ② (발화 vs 장면, 허용 범위)
  AL-->>RQ: 점수, 근거, cause
  RQ->>ST: NarrationCheck 저장 (리포트용)
  RQ-->>CLI: 응답
  alt 발화가 아직 final이 아님
    CLI-->>AG: stdout JSON status="pending", retry_after_ms / 종료 코드 0
  else
    CLI-->>AG: stdout JSON status="final" / 종료 코드 0
  end
```

### 4.4 `democue wait-change` 호출 시퀀스

```mermaid
sequenceDiagram
  autonumber
  participant AG as LLM 에이전트
  participant CLI as democue CLI
  participant RQ as 상주 엔진 요청 처리
  participant EB as EventBus
  participant ST as StateStore

  AG->>CLI: democue wait-change --text-appears 도착 --timeout-ms 8000
  CLI->>RQ: 요청 wait(condition, timeout_ms)
  RQ->>ST: 현재 상태로 즉시 평가
  alt 이미 만족
    RQ-->>CLI: satisfied=true, elapsed_ms=0
  else
    RQ->>EB: 구독(scene_changed, ocr_ready)
    loop 이벤트마다 (제한시간까지)
      EB-->>RQ: 이벤트
      RQ->>ST: 조건 재평가
    end
    RQ-->>CLI: satisfied=true/false, 매칭 근거
  end
  CLI-->>AG: stdout JSON / 종료 코드 0
```

### 4.5 동기화 방식 [설계안]

| 대상 | 방식 | 이유 |
|------|------|------|
| `FrameQueue`, `OcrRequestQueue` | 고정 용량 큐 + mutex/condition_variable | 생산자·소비자가 1:1이고 30Hz 수준이라 lock-free가 필요 없다. 측정 후 병목이면 SPSC 링으로 교체한다. |
| `AudioRing` | SPSC lock-free 링 버퍼 | 오디오 콜백(T4)은 블로킹이 금지된다. |
| `StateStore` | `std::shared_mutex`(다중 읽기·단일 쓰기), 조회는 값 복사로 반환 | CLI 조회가 처리 스레드를 막지 않고, 비교 계층에 넘긴 데이터가 이후 변경에 영향받지 않게 한다. |
| `EventBus` | condition_variable + 이벤트 시퀀스 번호 | 대기 명령이 바쁜 대기 없이 깨어나고, 놓친 이벤트를 시퀀스 번호로 감지한다. |
| 카운터 | `std::atomic<uint64_t>` | Metrics 스레드가 락 없이 읽는다. |

---

## 5. 컴포넌트별 상세 설계

인터페이스는 시그니처 수준으로만 적는다(구현 코드 아님).

### 5.1 VideoSource

- **책임**: 프레임과 세션 시각을 내보낸다. 파일 모드는 실제 속도로 흘려보낸다. [확정]
- **인터페이스**

| 메서드 | 설명 |
|--------|------|
| `open(SourceConfig) -> Status` | 소스 열기. 해상도, fps 확인. |
| `start(SessionClock&)` | 캡처 스레드 시작. |
| `stop()` | 정지. |
| `info() -> SourceInfo` | 해상도, 명목 fps, 소스 종류(file/live). |
| 출력 | `FrameQueue`에 `Frame{t_ms, cv::Mat bgr, seq}` push |

- **구현체**
  - `FileVideoSource`: `cv::VideoCapture`로 디코딩하고, PTS 기준으로 벽시계에 맞춰 대기한 뒤 push한다. 재생 속도 배수(`speed=1.0` 기본)를 둔다. 이유: 평가 시 빠른 반복이 필요하지만 기본은 실시간 조건 재현이어야 한다. 오프라인 분석 모드에서는 `speed=max`(대기 없이 디코딩되는 대로 push, 큐가 차면 생산자가 기다림)를 쓴다.
  - `LiveVideoSource`: OBS 가상 카메라(`cv::VideoCapture`의 카메라 장치) 또는 OS 캡처 API. 어느 방식을 기본으로 할지는 **D-2**.
- **라이브러리**: OpenCV(videoio). OS 캡처 API는 D-1, D-2 결정에 따름.

### 5.2 AudioSource

- **책임**: 16 kHz mono float PCM을 세션 시각과 함께 `AudioRing`에 쓴다.
- **인터페이스**: `open(AudioConfig)`, `start(SessionClock&)`, `stop()`, 출력은 `AudioRing.write(samples, t_ms_of_first_sample)`.
- **구현체**
  - `FileAudioSource`: 영상 파일의 오디오 트랙을 디코딩해 `FileVideoSource`와 같은 세션 시계로 흘려보낸다. 별도 오디오 파일 지정과 오프셋 인자를 지원한다. 이 기능 하나로 평가용 합성 데이터(오디오만 밀기)와 오프라인 분석의 별도 TTS 오디오 입력을 함께 처리한다. 오프셋은 "별도 오디오의 0초가 영상의 몇 ms에 해당하는가"이다.
  - `LoopbackAudioSource`: 시스템 오디오 루프백 캡처. [확정] OS별 방식은 D-1, D-3(TTS 엔진과 출력 장치)에 따름.
- **리샘플링**: 장치 샘플레이트에서 16 kHz로 변환한다. 이유: whisper.cpp 입력 형식이 16 kHz mono다.
- **라이브러리**: OS 오디오 API 또는 크로스플랫폼 라이브러리(D-1). 파일 디코딩은 FFmpeg 계열 라이브러리가 필요하며 선택은 D-14.

### 5.3 VisionWorker (T2)

- **책임**: 장면 전환 검출, 움직임 검출, 안정 판정, 대표 프레임 선택, 변화 영역 검출, 자막 박스 검출, OCR 요청 생성. [확정 기능 목록]
- **처리 단계 (프레임마다)**

| 단계 | 방법 | 이유 |
|------|------|------|
| 다운스케일 | 긴 변 640 px 회색조 (초안) | 1080p 원본으로 차이 계산하면 33 ms 예산을 넘을 위험이 있고, 장면 전환 판정에는 저해상도로 충분하다. |
| 프레임 차이 | 직전 프레임과 절대차 평균 `diff_mean`, 변화 픽셀 비율 `diff_ratio` | 컷 전환과 부분 변화를 모두 잡는다. |
| 히스토그램 비교 | HSV 히스토그램 상관도 `hist_corr` | 프레임 차이만으로는 스크롤·애니메이션과 실제 화면 전환을 구분하기 어렵다. |
| 장면 전환 판정 | `hist_corr < T_hist` 또는 `diff_ratio > T_cut` | 두 지표를 OR로 묶어 페이드와 컷을 모두 잡는다. 임계값은 2단계 측정으로 정한다. |
| 움직임 | 최근 N 프레임 `diff_ratio` 이동 평균 | 안정 판정에 사용. |
| 안정 판정 | 움직임 < `T_motion`이 `stable_ms` 동안 유지 (초안 300 ms) | 전환 애니메이션 중간 프레임을 OCR하면 글자가 깨진다. 300 ms는 일반적인 UI 전환 애니메이션 시간보다 길게 잡은 시작값이며 실제 데모로 조정한다. |
| 입력 끝의 장면 | 입력이 끝나거나 멈췄을 때 마지막 장면이 아직 안정되지 않았으면 그때 안정으로 본다. 대표 프레임은 정착 중이었으면 그동안 가장 선명한 프레임, 아니면 마지막 프레임 | 그러지 않으면 마지막 화면은 OCR되지 않는다. 전환 중에 끝났으면 글자가 깨질 수 있지만, 읽지 않는 것보다 낫다. |
| 대표 프레임 | 안정 구간 프레임 중 라플라시안 분산(선명도) 최대 | 흐린 프레임 OCR을 피한다. |
| 변화 영역 | 장면 내 기준 프레임 대비 차이 마스크 → 모폴로지 → 외곽 사각형, 면적 비율 ≥ 0.5% (초안) | 같은 장면 안에서 일부 숫자만 바뀌는 경우(카운터, 토스트)를 잡아 부분 재OCR 대상으로 삼는다. |
| 부분 재OCR | 안정 장면에서 변화 영역이 생기면 해당 영역만 OCR 요청 | 전체 화면 OCR 대신 영역만 처리해 OCR 부하를 줄인다. |
| 자막 박스 | 하단 영역의 가로로 긴 고대비 글자 띠 검출 (형태학적 연산 + 종횡비) | 화면에 내레이션 자막이 찍히면 비교 ②가 자막과 내레이션을 비교해 항상 "일치"가 되는 오탐이 생긴다. 자막 블록은 별도 표시해서 비교에서 제외하거나 따로 쓴다. 영상에 자막이 존재하는지는 D-15. |
| OCR 전처리 | 대표 프레임 원본 해상도에서 ROI 자르기 | DBNet 입력 크기 조정은 OcrWorker가 담당. |

- **출력**: `StateStore.on_scene_start`, `on_scene_stable`, `on_change_region`, `OcrRequestQueue.push`.
- **라이브러리**: OpenCV(core, imgproc).

### 5.4 OcrWorker (T3)

- **책임**: 글자 검출(DBNet)과 한국어 인식(PaddleOCR rec)을 수행하고 `OcrBlock` 목록을 기록한다.
- **인터페이스**: `OcrEngine` 추상 인터페이스
  - `detect(const cv::Mat&) -> vector<RotatedBox>`
  - `recognize(const cv::Mat&, const vector<RotatedBox>&) -> vector<OcrBlock>`
  - 구현체 `OpenCvDnnOcrEngine`, `OnnxRuntimeOcrEngine`
- **런타임 선택**: OpenCV dnn을 우선 사용하고, 모델이 동작하지 않으면 ONNX Runtime C++로 대체한다. [확정] 두 구현을 같은 인터페이스 뒤에 두는 이유는 1단계 검증 결과에 따라 코드 변경 없이 설정으로 바꾸기 위해서다.
- **EAST는 사용하지 않는다.** [확정] (오래되었고 한글 UI 글자에 약함)
- **처리 순서**
  1. DBNet 검출 → 회전 박스
  2. 박스 정렬(위→아래, 왼→오른쪽) 및 줄 병합
  3. 박스별 원근 보정 crop → 인식 모델 입력 높이로 리사이즈
  4. PaddleOCR 한국어 인식 → CTC 디코딩 → `text`, `confidence`
  5. 후처리: 유니코드 NFC 정규화, `confidence < T_conf`(초안 0.5) 블록은 `low_confidence=true`로 표시(버리지 않음)
- **버리지 않고 표시하는 이유**: 버리면 "화면에 없다"는 잘못된 근거가 된다. 신뢰도는 점수 계산에서 가중치로 쓴다.
- **라이브러리**: OpenCV dnn 또는 ONNX Runtime, 모델은 DBNet ONNX + PaddleOCR 한국어 rec ONNX. 모델 버전 선택은 D-12.

### 5.5 AsrWorker (T5)

- **책임**: 시스템 오디오를 실시간 인식해 단어 단위 타임스탬프가 있는 발화를 만든다.
- **방법**
  - VAD로 발화 구간을 나눈다. VAD 방식(에너지 기반 / whisper.cpp 내장 VAD / 별도 모델)은 D-13.
  - 발화 진행 중에는 스텝(초안 500 ms)마다 최근 윈도우를 부분 디코딩해 `partial` 결과를 갱신한다. 이유: `wait-speech-end`와 `check` 명령이 진행 중 발화도 볼 수 있어야 한다.
  - VAD가 발화 종료(무음 `silence_ms`, 초안 500 ms)를 판정하면 발화 전체를 한 번 더 디코딩해 `final`로 확정한다. 이유: 부분 디코딩은 윈도우 경계에서 단어가 잘려 정확도가 낮다.
  - whisper.cpp의 토큰 타임스탬프를 단어 단위로 묶어 `Word{text, t_start_ms, t_end_ms, prob}`를 만든다. [확정: 단어 단위 타임스탬프]
  - 대본 활용: 같은 시간대에 등록된 의도 내레이션이 있으면 이를 디코딩 프롬프트로 넣어 어휘 편향을 준다. 단, 프롬프트 편향은 실제로 다르게 발음된 단어를 대본 쪽으로 끌고 갈 위험이 있으므로(비교 ①의 오독 검출을 가림) 프롬프트 사용 여부와 방식은 **D-6**에서 결정한다.
- **모델 크기**: D-5. 지연(3초 목표)과 한국어 정확도의 균형이 필요하다.
- **라이브러리**: whisper.cpp. [확정]

### 5.6 ScriptAligner (T5 내부)

- **책임**: 확정된 발화 단어열과 의도 내레이션 토큰열을 정렬해 비교 ①의 원자료를 만든다.
- **인터페이스**: `align(const NarrationIntent&, const Utterance&) -> ScriptAlignment`
- **방법**: 정규화된 토큰열 사이의 가중 편집 거리 정렬(7.2절). 오디오 수준 강제 정렬(CTC 기반 정렬기 등)을 추가할지는 D-6.
- **엔진 쪽에 두는 이유**: 발화 확정 즉시 정렬 결과를 저장해 두면 `democue check` 호출 시 계산 없이 반환할 수 있다. 의도가 발화보다 늦게 등록되면 `check` 요청 처리 중에 같은 알고리즘을 호출한다.

### 5.7 StateStore

- **책임**: 최근 구간의 장면 상태, 발화 기록, 의도 내레이션, 비교 결과를 시간순으로 보관하고 시간 범위 조회를 제공한다.
- **인터페이스**

| 메서드 | 설명 | 복잡도 목표 |
|--------|------|-------------|
| `current_scene() -> SceneState` | 현재 장면 스냅샷 | O(1) |
| `scenes_in(t0, t1) -> vector<SceneState>` | 시간 범위 장면 | O(log n + k) |
| `utterances_in(t0, t1) -> vector<Utterance>` | 시간 범위 발화 | O(log n + k) |
| `add_intent(NarrationIntent) -> intent_id` | 의도 등록 | O(log n) |
| `store_check(NarrationCheck)` | 비교 결과 저장(리포트용) | O(1) |
| `buffer_range() -> (t_min, t_max)` | 메모리에 남아 있는 구간 | O(1) |

- **보관 정책**: 메모리에는 최근 `retention_s`(초안 600 s)만 유지하고, 모든 레코드는 생성·갱신 시 `SessionLog`에 JSONL로 기록한다. 보관 시간은 D-9.
- **이미지 보관**: 장면마다 대표 프레임 1장만 JPEG로 디스크에 저장하고 경로만 메모리에 둔다. 이유: 1080p BGR 원본은 장당 약 6.2 MB라 메모리에 쌓을 수 없다.

### 5.8 EventBus

- **책임**: `scene_changed`, `scene_stable`, `ocr_ready`, `speech_started`, `speech_ended` 이벤트를 시퀀스 번호와 함께 발행하고 대기 명령(`wait-change`, `wait-speech-end`)의 대기자를 깨운다.
- **인터페이스**: `subscribe(mask) -> Subscription`, `Subscription.wait_until(deadline) -> optional<Event>`.

### 5.9 Metrics

- **책임**: 단계별 처리량, 지연, 큐 깊이, 버린 작업 수를 수집해 1초마다 기록한다. 상세는 9.5절.
- **인터페이스**: `counter(name).add(n)`, `histogram(name).record(ms)`, `gauge(name).set(v)`, `snapshot() -> MetricsSnapshot`.
- **히스토그램 구현**: 고정 버킷(1 ms 단위 0~2000 ms + 초과 버킷). 이유: p50/p95/max를 할당 없이 계산한다.

### 5.10 Engine 파사드

- **책임**: 위 컴포넌트를 조립하고 수명 주기를 관리한다. `start(SessionConfig)`, `stop() -> SessionSummary`, 조회·대기 메서드, `metrics()`.
- 상주 엔진 데몬의 본체다. 데몬은 이 파사드와 로컬 소켓 서버(T8)로 구성된다.

### 5.11 CLI `democue`

- **책임**: 에이전트용 명령과 개발용 명령을 제공한다. 인자 해석·검증, 로컬 소켓으로 상주 엔진에 요청 전달, 응답 봉투 JSON 출력, 종료 코드 설정만 한다.
- **에이전트용 명령** (상세는 8장): `start`, `stop`, `observe`, `check`, `wait-change`, `wait-speech-end`, `report`, `analyze`
- **개발용 명령** (`dev` 아래에 모음) [확정: 단독 실행 가능, 디버깅·벤치마크용]

| 서브커맨드 | 용도 |
|------------|------|
| `dev run --video <file> [--audio <file>] [--audio-offset-ms N] [--speed 1.0] --out <dir>` | 상주 엔진 없이 한 프로세스에서 파일 재생 전체 파이프라인 실행, 세션 로그 출력 |
| `dev ocr --image <file>` | 단일 이미지 OCR(1단계 검증용) |
| `dev bench --video <file> --stage vision\|ocr\|asr\|all` | 단계별 벤치마크, 지표 요약 출력 |
| `dev dump --session <dir>` | 세션 로그를 사람이 읽을 수 있는 표로 출력(디버깅용) |

- 개발용 명령을 `dev` 아래에 두는 이유: 에이전트가 `democue --help`에서 보는 명령을 8장의 8개로 줄여 잘못된 명령 선택을 줄인다. 개발용 명령은 사람용 표 출력을 허용한다.
- **출력 규칙**: 에이전트용 명령은 표준 출력에 JSON 한 개만 쓴다(8.1절). 로그는 표준 에러.

### 5.12 비교 계층

- **책임**: 엔진 스냅샷을 받아 비교 ①·② 보조 계산, 1차 점수, 화면 내부 정합성 검사, 리포트 생성을 한다. 순수 함수로 구성한다(입력 스냅샷 → 결과 객체). 이유: 상주 엔진 안에서 돌든 별도 프로세스에서 돌든 같은 코드로 테스트할 수 있다.
- **구현 언어**: C++. 엔진과 같은 CMake 프로젝트의 라이브러리로 두고, 데몬과 `democue report`(엔진 종료 후 세션 로그로 동작)가 같이 링크한다.

| 모듈 | 책임 | 사용 라이브러리 |
|------|------|-----------------|
| `normalize` | 한국어 정규화(공백·문장부호, 숫자 읽기 통일, 자모 분해) | 표준 라이브러리 + D-7 |
| `align` | 비교 ① 보조, 허용 범위 계산, 장면-발화 DTW | 표준 라이브러리 |
| `scoring` | 1차 점수 계산 | D-8 |
| `consistency` | 화면 내부 정합성 규칙 실행 | 규칙 파일(D-10) |
| `report` | 세션 로그를 읽어 리포트 생성 | JSON 라이브러리 |
| `rag` (2단계) | 저장소 인덱싱과 근거 검색 | D-17 |

- 한국어 정규화(`normalize`)는 엔진의 `ScriptAligner`도 같은 모듈을 쓴다. 이유: 비교 ①의 정렬과 비교 ②의 매칭이 같은 정규화 규칙을 써야 결과가 서로 맞는다.

## 6. 핵심 데이터 구조

필드 타입 표기: `int64`, `float`(0~1 범위는 명시), `string`, `enum`, `[]`는 배열. 시각은 모두 세션 시각 `t_ms`(int64). 좌표는 원본 프레임 픽셀 기준 `[x, y, w, h]`.

### 6.1 SceneState (장면 상태)

| 필드 | 타입 | 설명 |
|------|------|------|
| `scene_id` | int64 | 세션 내 단조 증가 장면 번호 |
| `t_start_ms` | int64 | 장면 시작 시각 |
| `t_end_ms` | int64 \| null | 장면 종료 시각(진행 중이면 null) |
| `t_stable_ms` | int64 \| null | 안정 판정 시각 |
| `stable` | bool | 현재 안정 상태 여부 |
| `transition` | enum `cut` \| `gradual` \| `start` | 장면 전환 종류 |
| `transition_score` | object `{hist_corr, diff_ratio}` | 전환 판정 근거 수치 |
| `motion_level` | float 0~1 | 최근 움직임 수준 |
| `keyframe` | object `{t_ms, sharpness, image_path}` | 대표 프레임 |
| `ocr_status` | enum `none` \| `pending` \| `ready` \| `dropped` \| `failed` | OCR 상태 |
| `ocr_latency_ms` | int64 \| null | 장면 전환부터 OCR 결과 확보까지 |
| `ocr_blocks` | `OcrBlock[]` | OCR 결과 |
| `change_regions` | `ChangeRegion[]` | 장면 내 변화 영역 |
| `subtitle_boxes` | `[x,y,w,h][]` | 자막 박스 위치 |
| `consistency` | `ConsistencyFinding[]` | 화면 내부 정합성 결과(비교 계층에서 계산 후 저장) |

### 6.2 OcrBlock

| 필드 | 타입 | 설명 |
|------|------|------|
| `block_id` | string | `"{scene_id}:{index}"` |
| `text` | string | 인식 문자열(NFC) |
| `text_norm` | string | 정규화 문자열(7.1절) |
| `confidence` | float 0~1 | 인식 신뢰도 |
| `low_confidence` | bool | `confidence < T_conf` |
| `bbox` | `[x,y,w,h]` | 외곽 사각형 |
| `polygon` | `[[x,y]×4]` | 회전 박스 |
| `line_index` | int | 읽기 순서상 줄 번호 |
| `role` | enum `ui` \| `subtitle` | 자막 박스와 겹치면 `subtitle` |
| `source` | enum `full` \| `region` | 전체 OCR / 변화 영역 재OCR |
| `t_ms` | int64 | OCR 대상 프레임 시각 |

### 6.3 ChangeRegion

| 필드 | 타입 | 설명 |
|------|------|------|
| `bbox` | `[x,y,w,h]` | 영역 |
| `area_ratio` | float 0~1 | 화면 대비 면적 |
| `t_ms` | int64 | 검출 시각 |
| `ocr_block_ids` | string[] | 이 영역을 재OCR한 결과 |

### 6.4 Utterance (발화 기록)

| 필드 | 타입 | 설명 |
|------|------|------|
| `utterance_id` | int64 | 단조 증가 번호 |
| `t_start_ms` / `t_end_ms` | int64 | VAD 기준 발화 구간 |
| `status` | enum `partial` \| `final` | 확정 여부 |
| `text` | string | 인식 문장 |
| `text_norm` | string | 정규화 문장 |
| `words` | `Word[]` | 단어 단위 결과 |
| `avg_prob` | float 0~1 | 평균 토큰 확률 |
| `asr_latency_ms` | int64 \| null | 발화 종료부터 final 확정까지 |
| `degraded` | bool | 백프레셔로 오디오 일부를 건너뛰었으면 true |
| `intent_id` | int64 \| null | 정렬된 의도 내레이션 |

`Word`: `{text, text_norm, t_start_ms, t_end_ms, prob, morphs}`. `morphs`는 Kiwi가 그 단어 안에서 찾은 형태소 목록이다(7.3). 형태소마다 `[형태, 품사, 시작, 끝]`이고 시작·끝은 그 단어 글자의 코드 포인트 위치다(`"지도에서"` → `[["지도","NNG",0,2],["에서","JKB",2,4]]`). final에만 채운다.

### 6.5 NarrationIntent (의도 내레이션)

| 필드 | 타입 | 설명 |
|------|------|------|
| `intent_id` | int64 | 등록 순서 번호 |
| `text` / `text_norm` | string | 의도 텍스트 |
| `t_start_ms` / `t_end_ms` | int64 | 에이전트가 전달한 의도 구간(세션 시각으로 변환) |
| `tokens` | string[] | 정규화 토큰 |
| `content_terms` | string[] | 비교 ②에 쓰는 내용어(7.3절) |
| `deixis` | enum `none` \| `past` \| `future` | 지시 표현 종류(7.4절) |
| `comparable_hint` | enum `auto` \| `screen` \| `none` | 에이전트가 준 비교 대상 힌트(D-16) |

### 6.6 NarrationCheck (비교 결과)

| 필드 | 타입 | 설명 |
|------|------|------|
| `check_id` | int64 | 번호 |
| `intent_id` | int64 | 대상 의도 |
| `status` | enum `final` \| `pending` \| `no_speech` | 결과 확정 여부 |
| `speech` | `SpeechFidelity` | 비교 ① |
| `screen` | `ContentSync` | 비교 ② |
| `cause` | enum `none` \| `tts` \| `screen_timing` \| `content` \| `unknown` \| `off_screen` | 원인 분류(7.6절) |
| `computed_at_ms` | int64 | 계산 시각 |

`SpeechFidelity` (비교 ①)

| 필드 | 타입 | 설명 |
|------|------|------|
| `heard_text` | string | 실제로 들린 문장 |
| `utterance_ids` | int64[] | 사용된 발화 |
| `actual_start_ms` / `actual_end_ms` | int64 | 실제 발화 시각(첫·마지막 정렬 단어 기준) |
| `delay_ms` | int64 \| null | `actual_start_ms - intent.t_start_ms`. 의도 시각이 없으면 null |
| `timing_basis` | enum `intent` \| `none` | 지연 계산 기준. 오프라인에서 대본에 시각이 없으면 `none` |
| `overlap` | object \| null | `{with_utterance_id, overlap_ms}` 다른 발화와 겹치면 |
| `word_diffs` | `WordDiff[]` | `{op: missing\|substituted\|inserted, intended, heard, t_ms}` |
| `coverage` | float 0~1 | 의도 토큰 중 실제로 들린 비율 |
| `wer` | float ≥ 0 | 토큰 오류율 |
| `fidelity_ok` | bool | `coverage ≥ T_cov` 그리고 `|delay_ms| ≤ T_delay` (임계값 D-8) |

`ContentSync` (비교 ②)

| 필드 | 타입 | 설명 |
|------|------|------|
| `comparable` | bool | 비교 대상 여부 |
| `not_comparable_reason` | enum \| null | `intro_hint` \| `no_content_terms` \| `no_screen_text` |
| `window` | object `{t0_ms, t1_ms, pre_ms, post_ms, deixis}` | 실제로 사용한 허용 범위 |
| `scenes` | `{scene_id, t_start_ms, t_end_ms, overlap_ms}[]` | 범위 안 장면 |
| `score` | float 0~1 \| null | 1차 일치 점수 |
| `best_scene_id` | int64 \| null | 점수가 가장 높은 장면 |
| `matched_terms` | `{term, block_id, ocr_text, similarity}[]` | 화면에서 찾은 내용어 |
| `unmatched_terms` | string[] | 못 찾은 내용어 |
| `shift_probe` | object \| null | `{best_shift_ms, score_at_best}` 시간 이동 탐색 결과(7.6절) |
| `sync_ok` | bool \| null | 지금 페이지보다 더 잘 맞는 다른 페이지가 없음(7.4 페이지 요약). 창 안에 OCR 못 한 장면이 있으면 `score ≥ T_sync` |

### 6.7 ConsistencyFinding (화면 내부 정합성)

| 필드 | 타입 | 설명 |
|------|------|------|
| `finding_id` | string | `"{scene_id}:{rule_id}:{n}"` |
| `scene_id` | int64 | 장면 |
| `rule_id` | string | 위반한 규칙 |
| `kind` | enum `count_mismatch` \| `exclusive_states` \| `value_mismatch` | 모순 종류 |
| `message_key` | string | 기계용 요약 키(예: `summary_count_vs_list`) |
| `evidence` | `{block_id, text, extracted}[]` | 근거 OCR 블록과 추출 값 |
| `expected` / `observed` | any | 예: `{event:"급가속", count:2}` / `{event:"급가속", count:0}` |
| `confidence` | float 0~1 | 근거 블록 OCR 신뢰도의 최솟값 |

### 6.8 ReportItem

| 필드 | 타입 | 설명 |
|------|------|------|
| `t_ms` | int64 | 정렬 기준 시각 |
| `type` | enum `speech_fidelity` \| `content_sync` \| `internal_consistency` \| `pipeline_gap` | 항목 종류 |
| `cause` | enum (6.6과 동일) | 원인 |
| `severity_score` | float 0~1 | 정렬·필터용 1차 수치(점수 미달 폭) |
| `ref` | object | `{check_id}` 또는 `{finding_id}` 또는 `{gap}` |
| `summary` | object | 기계용 요약(의도 텍스트, 들린 텍스트, 장면 OCR 상위 블록) |

`pipeline_gap`은 백프레셔로 OCR이 버려졌거나 오디오를 건너뛴 구간이다. 이유: 그 구간에서 "불일치 없음"은 "검사 못 함"과 구분돼야 한다.

### 6.9 MetricsSample

9.5절 참고.

---

## 7. 비교·정렬 알고리즘

### 7.1 한국어 텍스트 정규화 [설계안]

OCR, ASR, 의도 텍스트를 같은 형태로 맞춘 뒤 비교한다.

| 단계 | 내용 | 이유 |
|------|------|------|
| 유니코드 | NFKC 후 NFC | 전각 문자, 조합형 한글 차이를 없앤다. |
| 대소문자·문장부호 | 소문자화, 문장부호·특수문자 제거 | OCR이 구두점을 자주 틀린다. |
| 띄어쓰기 | 비교 시 공백 무시 옵션 + 토큰화 | 한국어 OCR과 ASR 모두 띄어쓰기가 불안정하다. |
| 숫자 | 아라비아 숫자 ↔ 한자어·고유어 수 읽기 통일("2회" ↔ "이 회" ↔ "두 번") | TTS는 숫자를 말로 읽고 ASR은 둘 중 하나로 적으므로, 통일하지 않으면 숫자가 전부 오독으로 잡힌다. 규칙 범위는 D-7. |
| 토큰화 | 공백 토큰. 내용어는 형태소 분석기 Kiwi의 품사로 가린다(7.3, D-7) | 조사·어미를 접미 목록으로 짐작하면 명사와 서술어를 자주 헷갈린다. |
| 유사도 | 자모 단위 편집 거리 기반 유사도 `sim(a,b) = 1 - lev_jamo(a,b)/max_len` | 한 글자 오인식(예: "급가속"→"급가송")을 부분 일치로 잡는다. |

### 7.2 비교 ①: 의도 vs 실제 발화

**입력**: `NarrationIntent`, 의도 구간 `[s, e]`와 겹치거나 `[s - 2 s, e + T_late]` 안에 시작한 final 발화들 (초안 `T_late` = 5 s, 이유: TTS 시작 지연이 수 초 날 수 있고, 평가의 최대 밀림 10 s 중 절반까지는 같은 문장으로 묶어 지연으로 보고 그 이상은 별개 발화로 본다. 측정 후 조정).

**의도 시각이 없는 경우 (오프라인 분석)**: 대본에 줄별 시각이 없으면 의도 구간 `[s, e]`를 알 수 없다. 이때는 대본 전체 줄 순서와 발화 전체를 단조 정렬(7.7절과 같은 DTW, 비용은 7.2의 국소 정렬 점수)해서 줄마다 대응 발화를 찾고, 비교 ①의 내용 차이(누락·오독)만 계산한다. `delay_ms`는 `null`로 두고 `timing_basis = "none"`으로 표시한다. 이유: 기준 시각이 없는 지연값은 의미가 없고, 0으로 채우면 "지연 없음"으로 잘못 읽힌다. 대본 형식은 D-27.

**절차**

1. 후보 발화들의 단어를 시간순으로 이어 붙인다.
2. 의도 토큰열 `I`와 발화 토큰열 `H` 사이를 가중 편집 거리로 정렬한다. 치환 비용은 `1 - sim(i, h)`, 삽입·삭제 비용은 1. 국소 정렬(Smith-Waterman 형태)을 써서 앞뒤 다른 문장의 단어가 섞여도 의도 문장 구간만 잡는다.
3. 정렬 결과로 `WordDiff` 생성: 삭제 → `missing`, `sim < T_word`(초안 0.8) 치환 → `substituted`, 삽입 → `inserted`.
4. `coverage = 일치 토큰 수 / |I|`, `wer = (S + D + I) / |I|`.
5. 타이밍
   - `actual_start_ms` = 첫 정렬 단어의 `t_start_ms`
   - `delay_ms = actual_start_ms - intent.t_start_ms`
   - 겹침: 정렬 구간이 다른 의도에 정렬된 발화 구간과 50 ms 이상 겹치면 `overlap` 기록(50 ms는 단어 타임스탬프 오차를 흡수하기 위한 초안 값).
6. `final` 발화가 하나도 없고 `partial`만 있으면 `status = pending`, 아무 발화도 없으면 `status = no_speech`.

**왜 국소 정렬인가**: 연속 내레이션에서 VAD가 두 문장을 한 발화로 묶거나 한 문장을 둘로 쪼갤 수 있으므로, 발화 경계에 의존하지 않고 텍스트로 구간을 찾아야 한다.

### 7.3 내용어 추출 [설계안]

비교 ②는 문장 전체가 아니라 화면에 나타날 법한 **내용어**로 한다.

- 실제 발화 단어마다 끝의 조사를 떼고 남은 글자를 내용어로 쓴다. 조사는 형태소 분석기 Kiwi가 단어 끝에서 J로 시작하는 품사(JKS, JKC, JKG, JKO, JKB, JKV, JKQ, JX, JC)로 태깅한 형태소들이다. 화자가 말한 글자에서 첫 조사의 시작 위치로 자른다("담당자별로" → 담당자별, "지도에서" → 지도, "위치에서만" → 위치). [확정] D-7
- 서술어 어미 목록, 어미처럼 끝나는 명사 목록, 받침 규칙으로 서술어를 버리고, 불용어 목록의 말을 버린다. 조사가 있는 단어는 서술어로 보지 않는다. 이 짐작은 Kiwi로 바꾸지 않았다. 바꿔 잰 결과가 나빴기 때문이다(D-7).
- 태깅은 데몬이 분석 시점에 한다. final 발화를 세션 로그에 쓰기 전에 단어마다 `morphs`를 채운다(6.4). `democue report`는 로그만 읽고 Kiwi를 링크하지 않는다(R-14). `morphs`가 없는 옛 로그의 단어는 내용어를 내지 않는다.
- 숫자를 담은 단어(정규화 뒤 숫자가 있는 단어, "두 번" → "2회")는 조사를 뗀 뒤 서술어·불용어·글자 수와 상관없이 내용어로 둔다. 숫자와 단위가 두 단어로 나뉘면 하나로 붙인다.
- 정규화(7.1) 뒤 한 글자인 내용어는 버린다. 이유: 한 음절은 OCR 블록의 부분 문자열로 너무 쉽게 맞는다.
- 지시 표현 사전은 설정 파일로 둔다. 이유: 앱 도메인마다 다르다.

**왜 실제 발화 기준인가**: 비교 ②는 "실제로 나온 말 vs 화면"이다. [확정] 의도 텍스트의 내용어는 비교 ①이 실패했을 때 원인 분석 보조로만 쓴다.

### 7.4 허용 시간 범위

발화 구간 `[a, b]`(실제 발화 시각)에 대해 비교 창 `[a - pre, b + post]`를 쓴다.

| 지시 표현 종류 | 예 | `pre` (초안) | `post` (초안) | 이유 |
|---------------|-----|-------------|--------------|------|
| `none` | 일반 설명 | 1,000 ms | 1,000 ms | 화면 전환과 말 시작 사이의 자연스러운 어긋남을 흡수한다. |
| `past` | "방금 보신 것처럼", "앞에서" | 10,000 ms | 0 ms | 이미 지나간 화면을 가리키므로 과거로 넓힌다. |
| `future` | "다음으로", "이제 보실" | 0 ms | 5,000 ms | 곧 나올 화면을 가리키므로 미래로 넓힌다. 단, 실시간 호출 시점에는 미래 화면이 없으므로 `status=pending`으로 두고 창이 닫힌 뒤 확정한다. |

- 지시 표현 판정은 발화 앞부분 N 토큰(초안 5)에서 사전 매칭으로 한다.
- 예고 (2026-12-02, 사용자 결정): 지시 표현이 없어도, 단어가 들린 순간 재생 중인 장면의 **바로 다음 장면**은 비교 대상에 넣는다. 시연 내레이션은 다음 조작을 먼저 말한다("기어를 주행으로 바꾸고 속도를 올립니다"를 아직 정차 화면에서). 이것은 불일치가 아니다. 두 장면 이상 앞선 말과 이미 지나간 화면을 말하는 것은 그대로 불일치다. 같은 로그 34개 재채점: 검출률 0.726 → 0.629, 정상 문장 오탐 71 → 36(162개 중), 실제 시연 3개의 어긋남 48 → 41(94문장 중). 평가 세트 E1(앞당김)과 E2(자리 바꾸기)의 정답도 한 장면 먼저 말한 문장은 정상으로 고쳤다.
- 범위 값은 10장 평가에서 오탐률을 보고 조정한다. 범위가 넓을수록 우연 일치가 늘어 검출률이 떨어지므로, 평가 결과에 근거해야 한다.

- 페이지 요약 (2026-12-01 사용자 결정, 2026-12-02 적용): 내레이션은 페이지를 요약하므로 문장의 단어가 다 화면에 있어야 하는 것은 아니다. 단어 점수가 `T_sync`에 못 미쳐도, 문장 가운데 시점에 볼 수 있는 장면(그 다음 장면 포함)보다 세션의 다른 장면이 이 문장에 더 잘 맞지 않으면 통과다. 장면별 맞음은 제목·헤더(그 화면 보통 글자 높이의 1.4배 이상, 초안) 일치를 3배(초안)로 친다. 창 안에 OCR 못 한 장면이 있으면 이 상대 판정을 하지 않는다. 같은 로그 재채점(예고·off_screen 포함 기준): 실제 시연 94문장의 실패 25 → 17, 평가 34개 정상 문장 오탐 31 → 12(162개 중), 검출률 0.605 → 0.573. 제목 가중치 없이는 오탐 18, 검출률 0.589. 장면 판정 (2026-12-03): 창 안 장면을 모두 읽었으면 통과·실패는 이 상대 판정만으로 정한다. 창 안 화면들에서 단어를 모은 점수(`score`)는 근거로만 남기고, 창 안에 OCR 못 한 장면이 있을 때만 `T_sync`로 판정한다. 모은 점수는 문장의 단어가 화면 어딘가에 얼마나 있는지를 잴 뿐, 문장이 어느 페이지에 맞는지를 재지 않기 때문이다(이웃 장면들에 단어가 흩어져 있으면 틀린 장면에서도 통과했다). 다른 페이지는 25%(초안) 넘게 더 잘 맞아야 증거로 친다. 한 앱의 화면은 단어를 나눠 갖고 OCR은 어느 화면에서나 일부 단어를 놓치기 때문이다. 또 지금 장면과 같은 페이지인 장면(정확히 같은 글자 블록을 둘 이상, 작은 쪽 블록의 절반(초안) 이상 함께 가진 장면)은 다른 페이지가 아니라 지금 페이지로 친다. 실제 시연은 같은 화면을 다시 보여 주고, 움직이는 슬라이드와 스크롤은 한 페이지를 여러 장면으로 나눈다. 같은 로그 재채점: 실제 시연 94문장의 실패 17 → 8, 평가 34개 검출률 0.573 → 0.605, 정상 문장 오탐 12 → 12(162개 중). 원인 분석은 `docs/decisions/page-fit.md`.

### 7.5 비교 대상 아님 판정

다음 중 하나면 `comparable = false`로 두고 점수를 매기지 않는다.

| 순서 | 조건 | `not_comparable_reason` | 이유 |
|------|------|-------------------------|------|
| 1 | 에이전트가 `comparable_hint = "none"` 전달 | `intro_hint` | 대본을 쓴 에이전트가 가장 정확히 안다. |
| 2 | 내용어가 0개 | `no_content_terms` | 비교할 근거가 없다. |
| 3 | 창 안 모든 장면의 UI OCR 블록이 0개 | `no_screen_text` | 화면 글자가 없으면 OCR 기반 비교가 불가능하다. 불일치로 보고하면 오탐이 된다. |

자동 판정(힌트 없이 인트로를 알아내는 방법)을 어디까지 할지는 **D-16**. 예를 들어 "세션 전체 OCR 어휘와 내용어가 하나도 겹치지 않으면 비교 대상 아님" 같은 규칙은 바로 이 도구가 잡아야 할 진짜 불일치(예시의 "도착 후" 내레이션)까지 숨길 수 있어 기본으로 넣지 않는다.

### 7.6 점수 계산과 원인 분류

#### 점수 (1차, 기본안 = 후보 A, 최종은 D-8)

창 안의 각 장면 `k`에 대해:

```
match(t, k)  = max over UI 블록 b in k of  sim(t, b.text_norm 부분문자열) × w_conf(b)
score_k      = Σ_t idf(t) × [match(t,k) ≥ T_term] × match(t,k)  /  Σ_t idf(t)
score        = max_k score_k  (best_scene_id = argmax)
```

- `sim`은 7.1의 자모 유사도이며, OCR 블록 문자열 안에서 내용어 길이의 창을 밀며 최대값을 취한다(부분 문자열 매칭). 이유: OCR 블록은 "급가속 2회"처럼 여러 단어가 붙어 있다.
- `w_conf(b) = min(1, b.confidence / T_conf)`. 이유: 신뢰도 낮은 OCR이 일치·불일치 근거를 과하게 만들지 않게 한다.
- `idf(t)`: 세션 전체 장면 OCR에서 해당 단어가 나타난 장면 비율의 역수 로그. 이유: 모든 화면에 있는 메뉴 문구("홈", "설정")가 일치 점수를 부풀리지 않게 한다. 세션 초반에는 통계가 없으므로 균등 가중치로 시작한다.
- 장면별 최대값을 쓰는 이유: 창 안에 여러 장면이 있을 때 말과 가장 잘 맞는 장면 하나가 있으면 일치로 본다(허용 범위의 의미와 같다).
- `role = subtitle` 블록은 기본적으로 제외한다(5.3절).

**예시**: 내레이션 "도착 후에는 점수만 남기지 않습니다" → 내용어 {도착, 점수, 남기지}("후에는"은 조사를 떼면 한 글자라 버린다. "남기지"의 "지"는 Kiwi가 연결 어미로 태깅해 떼지 않는다). 화면 OCR {정차 중, 잠깐 멈췄어요, 아직 미정, 가는 길}. 매칭 0개 → `score = 0`, `unmatched_terms = [도착, 점수, 남기지]`, 근거로 화면 블록 전체를 함께 반환한다. "주행 중 화면이라 도착 설명과 맞지 않는다"는 의미 판단은 에이전트가 한다. 이것이 도구 원칙(증거 + 1차 점수)이다.

#### 시간 이동 탐색 (shift probe)

`sync_ok = false`이면 창을 `±{1, 2, 3, 5, 10} s`(초안, 평가 밀림 값과 맞춤) 이동해 점수를 다시 계산하고, 최고 점수와 이동량을 `shift_probe`에 기록한다. 이유: "말은 맞는데 화면이 늦게/일찍 바뀌었다"와 "말 자체가 화면과 무관하다"를 구분하는 근거가 된다.

#### 원인 분류 (G3)

| 조건 | `cause` | 해석 |
|------|---------|------|
| ① 정상, ② 정상 | `none` | 문제 없음 |
| ① 비정상 (`coverage < T_cov` 또는 오독 존재) | `tts` | 의도와 다른 소리가 나갔다. ②의 결과와 무관하게 먼저 TTS를 의심한다. |
| ① 지연만 큼 (`|delay_ms| > T_delay`), 내용 정상, ② 비정상이지만 `shift_probe` 점수 ≥ `T_sync` | `tts` (하위 `timing`) | 말이 늦게 나와 화면과 어긋났다. |
| ① 정상, ② 비정상, 창에서 못 맞춘 단어가 세션의 어느 화면에도 없음 | `off_screen` | 화면을 읽는 말이 아니라 설명·캐릭터 동작·대사일 가능성이 크다. 화면 근거가 없으므로 실패로 세지 않고 낮은 심각도(초안 0.25)로 보고해 에이전트가 판단한다(2026-12-02, 사용자 결정). 못 맞춘 단어가 다른 장면에 있으면 아래 두 줄이다. |
| ① 정상, ② 비정상, `shift_probe` 점수 ≥ `T_sync` | `screen_timing` | 말은 의도대로 나왔고 화면 전환 시점이 어긋났다. |
| ① 정상, ② 비정상, `shift_probe`로도 미달 | `content` | 말과 화면 내용이 맞지 않는다(대본 또는 앱 상태 문제). |
| 판정 근거 부족(OCR 누락 구간, 발화 없음) | `unknown` | `pipeline_gap`과 함께 보고. |

임계값 `T_cov`, `T_delay`, `T_sync`, `T_term`의 초기값과 결정 방식은 D-8. 평가 데이터로 ROC를 그려 오탐률 목표를 만족하는 값으로 정한다.

### 7.7 장면-발화 전체 정렬 (DTW, 리포트용)

- 세션 종료 후 발화 열 `U = [u_1..u_n]`(비교 대상만)과 장면 열 `S = [s_1..s_m]` 사이에 단조 정렬을 구한다.
- 비용 `C(i, j) = 1 - score(u_i, s_j)`에 시간 거리 패널티 `λ × |center(u_i) - center(s_j)| / 1000`을 더한다.
- 단조성 제약(발화 순서와 장면 순서는 같은 방향으로 진행)을 두는 DTW를 쓴다. 이유: 데모는 대본 순서대로 진행되므로, 구간 순서가 섞인 경우(평가의 셔플 데이터) 정렬 경로가 시간축에서 크게 벗어나는 것으로 드러난다.
- 출력: 발화별 정렬 장면, 정렬 장면과 실제 시간대 장면의 시간 차. 시간 차가 `T_shift`(초안 3 s) 이상인 발화는 `content_sync` 리포트 항목에 `dtw_offset_ms`로 추가 근거를 붙인다.
- DTW 외 방식(예: 순서 제약 없는 이분 매칭)은 D-8에서 함께 비교한다.

### 7.8 화면 내부 정합성 검사

장면이 안정되고 OCR이 준비되면(`ocr_ready`) 실행한다.

1. **값 추출**: OCR 블록에서 패턴으로 구조화 값을 뽑는다.
   - 수량 패턴: `<라벨> <숫자><단위>` → `{label:"급가속", count:2}`
   - 목록 항목: 같은 x 정렬·일정 줄 간격으로 반복되는 블록 묶음 → 항목 라벨 목록
   - 상태 문구: 사전에 등록된 상태어(예: "정차 중", "주행 중", "도착") 매칭
2. **규칙 실행**

| 규칙 종류 | 판정 | 예 |
|-----------|------|-----|
| `count_mismatch` | 요약 수량 ≠ 같은 화면 목록에서 해당 라벨 항목 수 | "급가속 2회" vs 목록 급가속 0개 |
| `exclusive_states` | 서로 배타적인 상태어가 동시에 보임 | "도착" 과 "주행 중" 동시 표시 |
| `value_mismatch` | 같은 라벨의 값이 화면 두 곳에서 다름 | 상단 "총 3건", 하단 "총 4건" |

3. **목록이 화면 밖으로 잘린 경우**: 목록이 화면 하단 경계에 닿아 있으면(스크롤 가능성) `count_mismatch`의 `confidence`를 0.5배로 낮추고 `evidence`에 `list_truncated=true`를 붙인다. 이유: 스크롤 아래 항목이 있을 수 있어 확정 모순이 아니다.

규칙을 앱마다 설정 파일로 정의할지, 범용 규칙만 둘지는 **D-10**.

---

## 8. CLI 명령 명세 (에이전트용)

### 8.1 공통 규칙

에이전트는 셸 명령으로 `democue <명령>`을 실행하고 표준 출력의 JSON을 읽는다. 요구사항 초안의 도구 7개를 명령 7개로 1:1 대응시켰다.

| 요구사항 초안의 도구 | CLI 명령 |
|------|------|
| `start_session` | `democue start` |
| `stop_session` | `democue stop` |
| `observe_screen` | `democue observe` |
| `check_narration` | `democue check` |
| `wait_for_change` | `democue wait-change` |
| `wait_for_speech_end` | `democue wait-speech-end` |
| `get_report` | `democue report` |
| (추가) 오프라인 분석 | `democue analyze` (8.9절) |

- **명령 하나 = 실행 한 번 = JSON 한 개.** 표준 출력에는 응답 봉투 JSON 한 개와 줄바꿈만 쓴다. 진행 로그와 경고는 표준 에러로 보낸다. 색상 코드(ANSI)는 쓰지 않는다. 이유: 에이전트가 표준 출력을 그대로 JSON으로 파싱할 수 있어야 한다.
- **세션 연결**: `start` 이후의 명령은 실행 중인 엔진에 붙어서 버퍼를 조회한다. CLI 프로세스는 로컬 소켓으로 상주 엔진 데몬에 요청을 보낸다(9.6절). 데몬을 누가 띄우는지, 세션을 어떻게 찾는지 같은 세부 사항은 D-23의 남은 항목이다. 모든 명령은 `--session <id>`로 세션을 지정할 수 있고, 생략하면 마지막으로 시작한 세션을 쓴다.
- **시각 인자 `<time>`**: ISO 8601 UTC 문자열(`2026-11-28T11:30:10.000Z`) 또는 세션 시각 `s:<ms>`(`s:190350`). 이유: 에이전트는 TTS 시작 시각을 벽시계로 알고 있고, 이전 응답에서 받은 세션 시각을 재사용할 수도 있다. 엔진이 세션 시작 시 벽시계-세션 시계 대응을 기록해 변환한다. 응답의 모든 시각은 `t_ms`(세션)와 `wall` 둘 다 준다.
- **영역 인자 `<bbox>`**: `x,y,w,h` (원본 프레임 픽셀).
- **긴 한국어 텍스트**: `--text` 대신 `--text-file <path>`를 쓸 수 있고, `--text-file -`는 표준 입력에서 읽는다. 이유: 따옴표·줄바꿈이 섞인 대본을 셸 인용 문제 없이 넘기기 위해서다.
- **응답 봉투**

```json
{
  "ok": true,
  "data": { },
  "error": null,
  "meta": { "command": "observe", "session_id": "s-20261128-112700", "now_ms": 183250, "engine_version": "0.1.0", "elapsed_ms": 4 }
}
```

실패 시 `ok=false`, `data=null`, `error = {code, message, retryable, details}`. `meta.elapsed_ms`는 CLI 프로세스 시작부터 출력까지 걸린 시간이다(9.4절 P4 측정용).

- **종료 코드**

| 종료 코드 | 의미 | 이유 |
|------|------|------|
| 0 | `ok=true` (대기 명령의 시간 초과 포함) | 시간 초과는 에이전트가 분기할 정상 결과다. |
| 1 | `ok=false` 실행 중 에러 (아래 에러 코드) | 에이전트가 JSON을 파싱하기 전에 성공·실패를 구분할 수 있다. |
| 2 | `ok=false` 인자 오류 (`INVALID_ARGUMENT`) | 셸 관례(사용법 오류 = 2)를 따른다. 이 경우에도 표준 출력에 JSON을 쓴다. |

JSON이 기준이고 종료 코드는 보조다. 둘이 어긋나면 버그다.

- **에러 코드**

| code | 의미 | retryable | 에이전트 권장 행동 |
|------|------|-----------|-------------------|
| `SESSION_NOT_STARTED` | 세션 없음 | false | `democue start` 실행 |
| `SESSION_ALREADY_RUNNING` | 중복 시작 | false | 기존 `session_id` 사용 또는 `democue stop` |
| `ENGINE_UNREACHABLE` | 세션은 기록돼 있지만 엔진에 연결할 수 없음(엔진 종료·충돌) | true | 잠시 후 재시도, 계속되면 `stop` 후 `start` |
| `INVALID_ARGUMENT` | 인자 형식 위반, `start > end` 등 | false | 인자 수정 |
| `SOURCE_UNAVAILABLE` | 캡처 장치·파일 열기 실패 | true | 설정 확인 후 재시도 |
| `RANGE_EVICTED` | 요청 구간이 메모리 버퍼에서 빠짐 | false | `democue report`로 조회 |
| `RANGE_IN_FUTURE` | 요청 구간이 현재 시각 이후 | true | `details.retry_after_ms` 후 재시도 |
| `MODEL_LOAD_FAILED` | OCR/ASR 모델 로드 실패 | false | 설치 확인 |
| `ENGINE_ERROR` | 처리 스레드 예외 | false | `stop` 후 재시작 |

대기 명령(`wait-change`, `wait-speech-end`)의 제한시간 초과는 에러가 아니라 `satisfied=false`(또는 `ended=false`)인 정상 응답이다.

- **결과의 성숙도**: OCR 대기 중이거나 발화가 final이 아니면 에러 대신 `status="pending"`과 부분 결과를 준다. 이유: 에이전트가 기다릴지 진행할지 스스로 정하게 한다.
- **사용법 확인**: 에이전트가 명령과 인자를 어떻게 알게 할지(`--help` 출력, JSON Schema 출력 명령, 별도 안내 문서)는 **D-25**.

이하 각 명령의 인자는 옵션 표로, 응답 `data`는 JSON Schema(draft 2020-12)로 적는다. 공통 타입 `$defs`는 8.10절에 모았다.

### 8.2 `democue start`

**설명**: 캡처와 처리를 시작한다. 명령은 엔진이 첫 프레임을 처리하기 시작하면 응답하고 끝나며, 엔진 데몬은 백그라운드에서 계속 돈다.

**사용법**: `democue start --video-kind <file|live> --video <경로|장치> --audio-kind <file|loopback|from_video> [옵션]`

| 옵션 | 값 | 기본값 | 설명 |
|------|-----|--------|------|
| `--video-kind` | `file` \| `live` | 필수 | 영상 입력 종류 |
| `--video` | 문자열 | 필수 | `file`이면 영상 경로, `live`면 캡처 장치 식별자(D-2) |
| `--speed` | 0.1~8 | 1.0 | 파일 재생 속도 배수 |
| `--audio-kind` | `file` \| `loopback` \| `from_video` | 필수 | 오디오 입력 종류 |
| `--audio` | 문자열 | 없음 | `file`이면 오디오 경로, `loopback`이면 장치 식별자 |
| `--audio-offset-ms` | 정수 | 0 | 평가용 오디오 이동 |
| `--script-file` | 경로 | 없음 | 선택. 전체 대본(줄 단위)을 미리 주면 정렬과 어휘 편향에 사용(D-6) |
| `--out` | 경로 | `./sessions` | 세션 로그 디렉터리 |
| `--profile` | 이름 | `default` | 임계값·사전·규칙 파일 묶음 |
| `--model-dir` | 경로 | 데몬 기본값 | 모델 파일 네 개와 Kiwi 모델 폴더 `kiwi/`가 있는 디렉터리. 없으면 `$DEMOCUE_MODEL_DIR`, 설치된 `democued` 옆 `../share/democue/models`, 빌드 때의 소스 `models/` 순서로 찾는다 |
| `--lang` | `ko` \| `en` | `ko` | 내레이션 언어. 음성 인식(whisper)을 이 언어로 고정한다. 발화마다 자동 감지하면 한국어 데모 속 영어 용어(BooBug, malloc)를 영어로 잘못 볼 수 있어 고정한다(소유자 결정 2026-12-05) |

**응답 `data`**

```json
{
  "type": "object",
  "properties": {
    "session_id": { "type": "string" },
    "started_at": { "$ref": "#/$defs/Timestamp" },
    "video_info": {
      "type": "object",
      "properties": { "width": {"type":"integer"}, "height": {"type":"integer"}, "fps": {"type":"number"}, "kind": {"type":"string"} }
    },
    "audio_info": {
      "type": "object",
      "properties": { "sample_rate": {"type":"integer"}, "kind": {"type":"string"} }
    },
    "models": {
      "type": "object",
      "properties": { "ocr_det": {"type":"string"}, "ocr_rec": {"type":"string"}, "ocr_runtime": {"enum":["opencv_dnn","onnxruntime"]}, "asr": {"type":"string"} }
    },
    "warmup_ms": { "type": "integer" },
    "log_dir": { "type": "string" }
  },
  "required": ["session_id", "started_at"]
}
```

**에러**: `SESSION_ALREADY_RUNNING`, `SOURCE_UNAVAILABLE`, `MODEL_LOAD_FAILED`, `INVALID_ARGUMENT`.

**예시**

```json
// 실행: democue start --video-kind live --video obs-virtual-camera --audio-kind loopback --audio default --out ./sessions
// 표준 출력:
{"ok": true,
 "data": {"session_id": "s-20261128-112700",
          "started_at": {"t_ms": 0, "wall": "2026-11-28T11:27:00.000Z"},
          "video_info": {"width": 1920, "height": 1080, "fps": 30, "kind": "live"},
          "audio_info": {"sample_rate": 16000, "kind": "loopback"},
          "models": {"ocr_det": "dbnet-...", "ocr_rec": "paddleocr-korean-...", "ocr_runtime": "opencv_dnn", "asr": "whisper-..."},
          "warmup_ms": 2140,
          "log_dir": "./sessions/s-20261128-112700"},
 "error": null,
 "meta": {"session_id": "s-20261128-112700", "now_ms": 2140, "engine_version": "0.1.0"}}
```

### 8.3 `democue stop`

**사용법**: `democue stop [--drain-timeout-ms <0~30000>]`

진행 중인 발화와 OCR을 최대 `--drain-timeout-ms`(기본 5,000) 동안 마무리한 뒤 엔진을 종료한다.

**응답 `data`**

```json
{
  "type": "object",
  "properties": {
    "session_id": { "type": "string" },
    "duration_ms": { "type": "integer" },
    "counts": {
      "type": "object",
      "properties": {
        "frames_in": {"type":"integer"}, "frames_processed": {"type":"integer"},
        "frames_dropped": {"type":"integer"}, "scenes": {"type":"integer"},
        "ocr_done": {"type":"integer"}, "ocr_dropped": {"type":"integer"},
        "utterances": {"type":"integer"}, "checks": {"type":"integer"}
      }
    },
    "latency_ms": {
      "type": "object",
      "description": "단계별 p50/p95/max",
      "additionalProperties": { "$ref": "#/$defs/LatencyStats" }
    },
    "report_ready": { "type": "boolean" },
    "log_dir": { "type": "string" }
  }
}
```

**에러**: `SESSION_NOT_STARTED`.

### 8.4 `democue observe`

**설명**: 현재(또는 지정 시각) 장면의 OCR 글자, 변화 영역, 장면 번호, 시각. [확정]

**사용법**: `democue observe [옵션]`

| 옵션 | 값 | 기본값 | 설명 |
|------|-----|--------|------|
| `--at` | `<time>` | 현재 | 조회 시각 |
| `--include-subtitles` | 플래그 | 꺼짐 | 자막 블록 포함 |
| `--min-confidence` | 0~1 | 0 | 이 값 미만 OCR 블록 제외 |
| `--max-blocks` | 1~500 | 200 | 반환 블록 수 상한 |

**응답 `data`**

```json
{
  "type": "object",
  "properties": {
    "scene": {
      "type": "object",
      "properties": {
        "scene_id": { "type": "integer" },
        "started": { "$ref": "#/$defs/Timestamp" },
        "stable": { "type": "boolean" },
        "motion_level": { "type": "number" },
        "ocr_status": { "enum": ["none", "pending", "ready", "dropped", "failed"] },
        "ocr_age_ms": { "type": "integer", "description": "OCR 대상 프레임이 몇 ms 전인지" }
      }
    },
    "text_blocks": {
      "type": "array",
      "items": {
        "type": "object",
        "properties": {
          "block_id": {"type":"string"}, "text": {"type":"string"},
          "confidence": {"type":"number"}, "bbox": {"$ref":"#/$defs/BBox"},
          "line_index": {"type":"integer"}, "role": {"enum":["ui","subtitle"]}
        }
      }
    },
    "full_text": { "type": "string", "description": "읽기 순서로 이은 문자열" },
    "change_regions": {
      "type": "array",
      "items": { "type": "object", "properties": { "bbox": {"$ref":"#/$defs/BBox"}, "area_ratio": {"type":"number"}, "t_ms": {"type":"integer"} } }
    },
    "consistency": { "type": "array", "items": { "$ref": "#/$defs/ConsistencyFinding" } }
  }
}
```

**에러**: `SESSION_NOT_STARTED`, `RANGE_EVICTED`, `RANGE_IN_FUTURE`.

**예시 (OCR 대기 중)**

```json
{"ok": true,
 "data": {"scene": {"scene_id": 42, "started": {"t_ms": 183020, "wall": "2026-11-28T11:30:03.020Z"},
                    "stable": false, "motion_level": 0.31, "ocr_status": "pending", "ocr_age_ms": null},
          "text_blocks": [], "full_text": "", "change_regions": [], "consistency": []},
 "error": null, "meta": {"session_id": "s-20261128-112700", "now_ms": 183250, "engine_version": "0.1.0"}}
```

**예시 (화면 내부 모순 포함)**

```json
{"ok": true,
 "data": {"scene": {"scene_id": 57, "started": {"t_ms": 241500, "wall": "2026-11-28T11:31:01.500Z"},
                    "stable": true, "motion_level": 0.01, "ocr_status": "ready", "ocr_age_ms": 420},
          "text_blocks": [
            {"block_id": "57:0", "text": "주행 요약", "confidence": 0.97, "bbox": [80, 120, 300, 48], "line_index": 0, "role": "ui"},
            {"block_id": "57:3", "text": "급가속 2회", "confidence": 0.93, "bbox": [80, 260, 260, 40], "line_index": 3, "role": "ui"},
            {"block_id": "57:6", "text": "급정거", "confidence": 0.95, "bbox": [80, 520, 140, 40], "line_index": 6, "role": "ui"},
            {"block_id": "57:7", "text": "과속", "confidence": 0.96, "bbox": [80, 580, 100, 40], "line_index": 7, "role": "ui"}
          ],
          "full_text": "주행 요약 ... 급가속 2회 ... 급정거 과속",
          "change_regions": [],
          "consistency": [
            {"finding_id": "57:summary_count_vs_list:0", "scene_id": 57, "rule_id": "summary_count_vs_list",
             "kind": "count_mismatch", "message_key": "summary_count_vs_list",
             "expected": {"label": "급가속", "count": 2}, "observed": {"label": "급가속", "count": 0},
             "evidence": [{"block_id": "57:3", "text": "급가속 2회", "extracted": {"label": "급가속", "count": 2}},
                          {"block_id": "57:6", "text": "급정거", "extracted": {"list_item": "급정거"}},
                          {"block_id": "57:7", "text": "과속", "extracted": {"list_item": "과속"}}],
             "list_truncated": false, "confidence": 0.93}
          ]},
 "error": null, "meta": {"session_id": "s-20261128-112700", "now_ms": 241920, "engine_version": "0.1.0"}}
```

### 8.5 `democue check`

**설명**: 의도한 텍스트와 구간을 받아 비교 ①, ②의 결과를 돌려준다. [확정 인자: 의도한 텍스트, 시작, 끝]

**사용법**: `democue check (--text <문자열> | --text-file <경로|->) --start <time> [옵션]`

| 옵션 | 값 | 기본값 | 설명 |
|------|-----|--------|------|
| `--text` / `--text-file` | 문자열 / 경로 | 둘 중 하나 필수 | 의도한 내레이션(1~2,000자) |
| `--start` | `<time>` | 필수 | 의도 시작 시각 |
| `--end` | `<time>` | 없음 | 생략 시 아직 말하는 중으로 간주 |
| `--hint` | `auto` \| `screen` \| `none` | `auto` | 비교 대상 힌트(D-16) |
| `--wait-final-ms` | 0~10000 | 0 | 발화 확정까지 최대 대기. 0이면 즉시 응답 |

**응답 `data`**

```json
{
  "type": "object",
  "properties": {
    "check_id": { "type": "integer" },
    "intent_id": { "type": "integer" },
    "status": { "enum": ["final", "pending", "no_speech"] },
    "retry_after_ms": { "type": ["integer", "null"] },
    "speech": {
      "type": "object",
      "properties": {
        "heard_text": { "type": "string" },
        "actual_start": { "$ref": "#/$defs/Timestamp" },
        "actual_end": { "$ref": "#/$defs/Timestamp" },
        "delay_ms": { "type": "integer" },
        "overlap": { "type": ["object", "null"], "properties": { "with_utterance_id": {"type":"integer"}, "overlap_ms": {"type":"integer"} } },
        "word_diffs": {
          "type": "array",
          "items": { "type": "object", "properties": {
            "op": { "enum": ["missing", "substituted", "inserted"] },
            "intended": { "type": ["string", "null"] },
            "heard": { "type": ["string", "null"] },
            "t_ms": { "type": ["integer", "null"] } } }
        },
        "coverage": { "type": "number" },
        "wer": { "type": "number" },
        "fidelity_ok": { "type": "boolean" }
      }
    },
    "screen": {
      "type": "object",
      "properties": {
        "comparable": { "type": "boolean" },
        "not_comparable_reason": { "enum": ["intro_hint", "no_content_terms", "no_screen_text", null] },
        "window": { "type": "object", "properties": { "t0_ms": {"type":"integer"}, "t1_ms": {"type":"integer"}, "deixis": {"enum":["none","past","future"]} } },
        "scenes": { "type": "array", "items": { "type": "object", "properties": {
          "scene_id": {"type":"integer"}, "t_start_ms": {"type":"integer"}, "t_end_ms": {"type":["integer","null"]},
          "top_text": { "type": "array", "items": {"type":"string"}, "maxItems": 20 } } } },
        "score": { "type": ["number", "null"] },
        "best_scene_id": { "type": ["integer", "null"] },
        "matched_terms": { "type": "array", "items": { "type": "object", "properties": {
          "term": {"type":"string"}, "block_id": {"type":"string"}, "ocr_text": {"type":"string"}, "similarity": {"type":"number"} } } },
        "unmatched_terms": { "type": "array", "items": { "type": "string" } },
        "shift_probe": { "type": ["object", "null"], "properties": { "best_shift_ms": {"type":"integer"}, "score_at_best": {"type":"number"} } },
        "sync_ok": { "type": ["boolean", "null"] }
      }
    },
    "cause": { "enum": ["none", "tts", "screen_timing", "content", "unknown", "off_screen"] },
    "consistency": { "type": "array", "items": { "$ref": "#/$defs/ConsistencyFinding" }, "description": "창 안 장면들의 내부 모순" }
  }
}
```

**에러**: `SESSION_NOT_STARTED`, `INVALID_ARGUMENT`(`end < start`, 구간 > 60 s), `RANGE_EVICTED`.

**예시 (요구사항의 불일치 사례)**

```json
// 실행: democue check --text "도착 후에는 점수만 남기지 않습니다" --start 2026-11-28T11:30:10.000Z --end 2026-11-28T11:30:13.000Z
// 표준 출력:
{"ok": true,
 "data": {
   "check_id": 18, "intent_id": 18, "status": "final", "retry_after_ms": null,
   "speech": {
     "heard_text": "도착 후에는 점수만 남기지 않습니다",
     "actual_start": {"t_ms": 190350, "wall": "2026-11-28T11:30:10.350Z"},
     "actual_end":   {"t_ms": 192980, "wall": "2026-11-28T11:30:12.980Z"},
     "delay_ms": 350, "overlap": null, "word_diffs": [],
     "coverage": 1.0, "wer": 0.0, "fidelity_ok": true},
   "screen": {
     "comparable": true, "not_comparable_reason": null,
     "window": {"t0_ms": 189350, "t1_ms": 193980, "deixis": "none"},
     "scenes": [{"scene_id": 44, "t_start_ms": 185200, "t_end_ms": null,
                 "top_text": ["정차 중", "잠깐 멈췄어요", "아직 미정", "가는 길"]}],
     "score": 0.0, "best_scene_id": 44,
     "matched_terms": [], "unmatched_terms": ["도착", "점수", "남기지"],
     "shift_probe": {"best_shift_ms": 0, "score_at_best": 0.0},
     "sync_ok": false},
   "cause": "content",
   "consistency": []},
 "error": null,
 "meta": {"session_id": "s-20261128-112700", "now_ms": 195100, "engine_version": "0.1.0"}}
```

에이전트는 `cause = content`, `unmatched_terms`, `scenes[].top_text`를 보고 "도착 화면으로 이동한 뒤 다시 말한다" 같은 행동을 정한다.

**예시 (TTS 오독)**: `speech.word_diffs = [{"op":"substituted","intended":"급가속","heard":"급감속","t_ms":201200}]`, `fidelity_ok=false`, `cause="tts"`.

### 8.6 `democue wait-change`

**설명**: 특정 글자나 화면 변화가 나타날 때까지 대기한다. 화면이 준비된 뒤 말하게 해서 불일치를 사전에 막는다. [확정]

**사용법**: `democue wait-change --timeout-ms <0~60000> <조건 하나>`

조건 옵션은 아래 다섯 개 중 정확히 하나를 준다. 둘 이상이면 `INVALID_ARGUMENT`.

| 조건 | 추가 옵션 (기본값) | 참이 되는 때 |
|------|-------------------|-------------|
| `--text-appears <문자열>` | `--match contains\|exact\|regex\|fuzzy` (`fuzzy`), `--min-similarity` (0.85), `--region <bbox>` | 해당 글자가 OCR 결과에 나타남 |
| `--text-disappears <문자열>` | `--region <bbox>` | 해당 글자가 OCR 결과에서 사라짐 |
| `--scene-change` | `--after-scene <id>` (호출 시점 장면) | 지정 장면 이후 새 장면 시작 |
| `--region-change <bbox>` | `--min-area-ratio` (0.1) | 영역 안 변화 면적이 비율 이상 |
| `--stable` | `--for-ms` (500), `--no-require-ocr` | 화면이 지정 시간 동안 안정, 기본은 OCR 완료까지 |

- `--text-appears`는 OCR 결과로 평가하므로 OCR이 확보된 뒤에만 참이 된다. 이유: 글자가 화면에 그려졌어도 OCR되지 않았다면 이후 비교 ②도 그 글자를 볼 수 없다.
- 최대 60 s 제한 이유: 에이전트 실행 환경의 셸 명령 타임아웃에 걸리지 않게 하고, 더 긴 대기는 에이전트가 반복 실행하게 한다. 실행 환경별 타임아웃 값은 확인 필요(R-9).

**응답 `data`**

```json
{
  "type": "object",
  "properties": {
    "satisfied": { "type": "boolean" },
    "elapsed_ms": { "type": "integer" },
    "at": { "$ref": "#/$defs/Timestamp" },
    "scene_id": { "type": "integer" },
    "matched": { "type": ["object", "null"], "properties": {
      "block_id": {"type":"string"}, "text": {"type":"string"}, "similarity": {"type":"number"}, "bbox": {"$ref":"#/$defs/BBox"} } },
    "last_observed": { "type": "object", "description": "satisfied=false일 때 마지막 장면 요약", "properties": {
      "scene_id": {"type":"integer"}, "ocr_status": {"type":"string"}, "top_text": {"type":"array","items":{"type":"string"}} } }
  }
}
```

**예시**

```json
// 실행: democue wait-change --text-appears 도착 --timeout-ms 8000
// 표준 출력:
{"ok": true,
 "data": {"satisfied": true, "elapsed_ms": 2310,
          "at": {"t_ms": 197410, "wall": "2026-11-28T11:30:17.410Z"}, "scene_id": 45,
          "matched": {"block_id": "45:1", "text": "도착했어요", "similarity": 1.0, "bbox": [96, 210, 320, 52]},
          "last_observed": null},
 "error": null, "meta": {"session_id": "s-20261128-112700", "now_ms": 197420, "engine_version": "0.1.0"}}
```

### 8.7 `democue wait-speech-end`

**설명**: 현재 발화가 끝날 때까지 대기한다. [확정]

**사용법**: `democue wait-speech-end --timeout-ms <0~60000> [--no-require-final]`

기본은 ASR final 확정까지 기다린다. `--no-require-final`이면 VAD 발화 종료만 기다린다.

**응답 `data`**

```json
{
  "type": "object",
  "properties": {
    "ended": { "type": "boolean" },
    "was_speaking": { "type": "boolean", "description": "호출 시점에 말하고 있었는지" },
    "elapsed_ms": { "type": "integer" },
    "utterance": { "type": ["object", "null"], "properties": {
      "utterance_id": {"type":"integer"}, "text": {"type":"string"},
      "start": {"$ref":"#/$defs/Timestamp"}, "end": {"$ref":"#/$defs/Timestamp"},
      "status": {"enum":["partial","final"]}, "asr_latency_ms": {"type":["integer","null"]} } }
  }
}
```

호출 시점에 발화가 없으면 즉시 `ended=true, was_speaking=false`를 반환한다. 이유: 에이전트가 "말 끝났나?"를 확인하는 용도로도 쓸 수 있게 한다.

### 8.8 `democue report`

**설명**: 녹화 종료 후 전체 불일치 목록을 시간순으로 반환한다. [확정] 세션 진행 중에도 실행할 수 있으며 그때는 `partial=true`. 엔진이 종료된 뒤에도 세션 로그 디렉터리만으로 동작한다.

**사용법**: `democue report [옵션]`

| 옵션 | 값 | 기본값 | 설명 |
|------|-----|--------|------|
| `--session` | id | 마지막 세션 | 대상 세션 |
| `--types` | 쉼표 목록 `speech_fidelity,content_sync,internal_consistency,pipeline_gap` | 전부 | 항목 종류 필터 |
| `--min-severity` | 0~1 | 0 | 이 값 미만 제외 |
| `--include-ok` | 플래그 | 꺼짐 | 문제없는 check도 포함 |
| `--limit` | 1~1000 | 200 | 한 번에 반환할 항목 수 |
| `--cursor` | 문자열 | 없음 | 이전 응답의 `next_cursor` |
| `--out` | 경로 | `./sessions` | 세션을 찾을 로그 루트. `start --out`·`analyze --out`과 같은 곳이며, 그 안의 `sessions.jsonl`에서 세션을 찾는다 |

**응답 `data`**

```json
{
  "type": "object",
  "properties": {
    "session_id": { "type": "string" },
    "partial": { "type": "boolean" },
    "summary": { "type": "object", "properties": {
      "duration_ms": {"type":"integer"},
      "checks_total": {"type":"integer"}, "checks_not_comparable": {"type":"integer"},
      "issues_by_type": {"type":"object", "additionalProperties": {"type":"integer"}},
      "issues_by_cause": {"type":"object", "additionalProperties": {"type":"integer"}},
      "coverage": { "type": "object", "properties": {
        "ocr_scene_ratio": {"type":"number", "description":"OCR 완료 장면 / 전체 장면"},
        "asr_gap_ms": {"type":"integer"} } } } },
    "items": { "type": "array", "items": {
      "type": "object",
      "properties": {
        "t": { "$ref": "#/$defs/Timestamp" },
        "type": { "enum": ["speech_fidelity", "content_sync", "internal_consistency", "pipeline_gap"] },
        "cause": { "enum": ["none", "tts", "screen_timing", "content", "unknown", "off_screen"] },
        "severity_score": { "type": "number" },
        "intended_text": { "type": ["string", "null"] },
        "heard_text": { "type": ["string", "null"] },
        "scene_id": { "type": ["integer", "null"] },
        "screen_top_text": { "type": "array", "items": {"type":"string"} },
        "evidence": { "type": "object", "description": "check 또는 finding 원본" },
        "dtw_offset_ms": { "type": ["integer", "null"] },
        "code_evidence": { "type": "array", "description": "2단계 RAG. 1단계에서는 빈 배열",
          "items": { "type": "object", "properties": { "path": {"type":"string"}, "line": {"type":"integer"}, "snippet": {"type":"string"}, "score": {"type":"number"} } } }
      } } },
    "next_cursor": { "type": ["string", "null"] }
  }
}
```

**에러**: `SESSION_NOT_STARTED`(세션 기록 없음), `INVALID_ARGUMENT`.

### 8.9 `democue analyze`

**설명**: 이미 만들어진 영상을 사후에 분석해 불일치 리포트를 출력한다(G9). 데몬 없이 한 프로세스에서 끝까지 처리하고, 결과는 `democue report`와 같은 형식이다. 실행 방식(완료까지 기다릴지, 백그라운드로 돌리고 나중에 조회할지)은 **D-29**.

**사용법**: `democue analyze --video <파일> [옵션]`

| 옵션 | 값 | 기본값 | 설명 |
|------|-----|--------|------|
| `--video` | 경로 | 필수 | 분석할 영상. 완성 영상이면 오디오 트랙에서 내레이션을 인식한다 |
| `--tts-audio` | 경로 | 없음 | 별도 TTS 오디오. 주면 영상 오디오 트랙 대신 이 파일로 음성을 인식한다 (형식은 D-28) |
| `--tts-offset-ms` | 정수 | 0 | 별도 TTS 오디오의 0초가 영상의 몇 ms인지 |
| `--script-file` | 경로 | 없음 | 의도 내레이션 대본. 없으면 비교 ①을 건너뛰고 비교 ②와 화면 내부 정합성만 검사 (형식은 D-27) |
| `--out` | 경로 | `./sessions` | 세션 로그 디렉터리 |
| `--profile` | 이름 | `default` | 임계값·사전·규칙 파일 묶음 |
| `--model-dir` | 경로 | 데몬 기본값 | 모델 파일 네 개와 Kiwi 모델 폴더 `kiwi/`가 있는 디렉터리. 없으면 `$DEMOCUE_MODEL_DIR`, 설치된 `democued` 옆 `../share/democue/models`, 빌드 때의 소스 `models/` 순서로 찾는다 |
| `--lang` | `ko` \| `en` | `ko` | 내레이션 언어. 음성 인식(whisper)을 이 언어로 고정한다. 발화마다 자동 감지하면 한국어 데모 속 영어 용어(BooBug, malloc)를 영어로 잘못 볼 수 있어 고정한다(소유자 결정 2026-12-05) |
| `--types`, `--min-severity`, `--include-ok`, `--limit` | | | `democue report`와 같음 |

- **완성 영상과 별도 TTS의 차이**: 별도 TTS 오디오가 있으면 앱 효과음·배경음이 섞이지 않은 음성으로 인식하므로 ASR 정확도가 높고, 비교 ①(의도 vs 실제 발화)의 신뢰도가 올라간다. 완성 영상만 있으면 섞인 소리를 그대로 인식한다(R-16).
- **결과 해석의 차이**: 오프라인에서는 에이전트가 녹화 중에 의도 시각을 알려 주지 않았으므로, 대본에 시각이 없으면 `delay_ms = null`이고 원인 분류에서 `tts(timing)` 하위 분류를 쓰지 않는다. 화면 타이밍 문제는 `shift_probe`로 그대로 판정한다(7.6절).

**응답 `data`**: `democue report`의 응답(8.8절)에 아래 필드를 더한다.

```json
{
  "type": "object",
  "properties": {
    "input": { "type": "object", "properties": {
      "video": {"type":"string"}, "duration_ms": {"type":"integer"},
      "audio_source": {"enum":["video_track","tts_file"]}, "tts_offset_ms": {"type":"integer"},
      "script": {"enum":["none","text_only","timed"]} } },
    "processing": { "type": "object", "properties": {
      "wall_time_ms": {"type":"integer"}, "realtime_factor": {"type":"number", "description":"영상 길이 / 처리 시간"},
      "dropped_total": {"type":"integer", "description":"오프라인 모드에서는 0이어야 함(9.7절)"} } }
  }
}
```

**에러**: `INVALID_ARGUMENT`(파일 없음, 오프셋이 영상 길이 밖), `SOURCE_UNAVAILABLE`(디코딩 실패), `MODEL_LOAD_FAILED`.

**예시**

```json
// 실행: democue analyze --video demo_final.mp4 --tts-audio narration.wav --tts-offset-ms 1200 --script-file script.txt
// 표준 출력 (일부):
{"ok": true,
 "data": {"session_id": "a-20261128-123600", "partial": false,
          "input": {"video": "demo_final.mp4", "duration_ms": 312000, "audio_source": "tts_file", "tts_offset_ms": 1200, "script": "text_only"},
          "processing": {"wall_time_ms": 148000, "realtime_factor": 2.1, "dropped_total": 0},
          "summary": {"duration_ms": 312000, "checks_total": 41, "checks_not_comparable": 3,
                      "issues_by_type": {"content_sync": 2, "internal_consistency": 1},
                      "issues_by_cause": {"content": 1, "screen_timing": 1},
                      "coverage": {"ocr_scene_ratio": 1.0, "asr_gap_ms": 0}},
          "items": [{"t": {"t_ms": 190350, "wall": null}, "type": "content_sync", "cause": "content",
                     "severity_score": 1.0, "intended_text": "도착 후에는 점수만 남기지 않습니다",
                     "heard_text": "도착 후에는 점수만 남기지 않습니다", "scene_id": 44,
                     "screen_top_text": ["정차 중", "잠깐 멈췄어요", "아직 미정", "가는 길"],
                     "evidence": {}, "dtw_offset_ms": null, "code_evidence": []}],
          "next_cursor": null},
 "error": null,
 "meta": {"command": "analyze", "session_id": "a-20261128-123600", "now_ms": 312000, "engine_version": "0.1.0", "elapsed_ms": 148000}}
```

오프라인 모드에는 벽시계 기준이 없으므로 `Timestamp.wall`은 `null`이다(8.10절 `Timestamp` 정의에 반영).

### 8.10 공통 타입 `$defs`

응답 JSON에서 쓰는 공통 타입이다. 시각 인자 `<time>`은 8.1절의 문자열 형식이다.

```json
{
  "$defs": {
    "Timestamp": {
      "type": "object",
      "properties": { "t_ms": { "type": "integer" }, "wall": { "type": ["string", "null"], "format": "date-time", "description": "오프라인 분석에서는 null" } },
      "required": ["t_ms", "wall"]
    },
    "BBox": { "type": "array", "items": { "type": "integer" }, "minItems": 4, "maxItems": 4, "description": "[x, y, w, h] 원본 프레임 픽셀" },
    "LatencyStats": { "type": "object", "properties": { "p50": {"type":"number"}, "p95": {"type":"number"}, "max": {"type":"number"}, "count": {"type":"integer"} } },
    "ConsistencyFinding": {
      "type": "object",
      "properties": {
        "finding_id": {"type":"string"}, "scene_id": {"type":"integer"}, "rule_id": {"type":"string"},
        "kind": {"enum":["count_mismatch","exclusive_states","value_mismatch"]},
        "message_key": {"type":"string"}, "expected": {}, "observed": {},
        "evidence": {"type":"array","items":{"type":"object"}},
        "list_truncated": {"type":"boolean"}, "confidence": {"type":"number"}
      }
    }
  }
}
```

### 8.11 에이전트 사용 흐름 (권장)

**실시간 모드**


1. `democue start ...`
2. 앱 조작 → `democue wait-change --text-appears <글자>` 또는 `--stable` → 화면 준비 확인
3. TTS 재생 시작 시각 기록 → TTS 재생
4. `democue wait-speech-end` → `democue check --text ... --start ... --end ...`
5. `cause`가 `none`이 아니면 재녹화 여부 판단
6. 끝나면 `democue stop` → `democue report`

**오프라인 분석 모드**

1. `democue analyze --video <완성 영상> [--tts-audio <파일> --tts-offset-ms N] [--script-file <대본>]`
2. 출력의 `items`를 보고 재녹화·재편집할 구간을 판단(수정은 도구 밖에서)

---

## 9. 실시간 처리 설계

### 9.1 처리 예산

| 항목 | 값 | 근거 |
|------|-----|------|
| 프레임 간격 | 33.3 ms | 30 fps [확정] |
| T2 Vision 예산 | p95 ≤ 20 ms (초안) | 33.3 ms 중 큐 지터와 다른 스레드 경합 여유로 약 40%를 남긴다. |
| 장면 안정 → OCR 결과 | ≤ 1,000 ms [확정 초안] | OCR 큐 대기 + DBNet·인식 시간. 장면 시작부터 안정 판정까지는 크로스페이드 길이에 달려 있어 예산에 넣지 않는다(9.4 P2). 미달 시 13장 R-1·R-2 대응. |
| 발화 종료 → 비교 결과 확정 | ≤ 3,000 ms [확정 초안] | VAD 종료 판정 500 ms + final 디코딩 + 정렬(엔진) + 비교(비교 계층, 초안 ≤ 50 ms). final 디코딩에 남는 예산은 약 2.4 s이며, 모델 크기(D-5) 선택의 기준이 된다. |
| 조회 명령 응답 | p95 ≤ 50 ms (초안) | CLI 프로세스 기동부터 JSON 출력까지. `observe`, `check`(final 이후)는 기동 + 엔진 연결 + 스냅샷 복사 + 비교 계산만 한다. 에이전트 쪽 LLM 추론 시간(초 단위)에 비해 무시할 수 있는 수준을 목표로 한다. CLI는 C++ 네이티브 바이너리이고 로컬 소켓 왕복은 같은 기기 안 통신이므로 기동·연결 비용은 이 예산 안에 들어올 것으로 보며, P4로 확인한다. |

### 9.2 버퍼 크기 [설계안]

| 버퍼 | 용량 | 메모리 추정 | 근거 |
|------|------|-------------|------|
| `FrameQueue` (T1→T2) | 8 프레임 (≈ 267 ms) | 1080p BGR 6.2 MB × 8 ≈ 50 MB | T2의 일시적 지연(GC 없는 C++이라도 OS 스케줄링 지터)을 흡수하되, 오래 밀리면 최신성이 더 중요하므로 크게 잡지 않는다. |
| 프레임 풀 | 12 프레임 사전 할당 | ≈ 75 MB | 큐 8 + 처리 중 1 + 대표 프레임 후보 2 + 여유 1. 런타임 할당을 없애 지연 튐을 줄인다. |
| 대표 프레임 후보 | 장면당 1장(선명도 최대 갱신) | 6.2 MB | 안정 구간에서 가장 선명한 프레임만 유지. |
| `OcrRequestQueue` | 2 요청 | 프레임 참조만 | 큐가 길면 이미 지나간 장면을 OCR하느라 현재 장면 OCR이 늦어진다. 1초 목표를 지키려면 대기 요청이 거의 없어야 한다. |
| `AudioRing` | 30 s (16 kHz mono float) | 1.9 MB | ASR 윈도우(최대 30 s, whisper 입력 길이)와 final 재디코딩 범위를 덮는다. |
| `StateStore` 메모리 보관 | 최근 600 s (초안, D-9) | 장면당 수 KB × 수백 개 | 에이전트가 되돌아보는 범위("방금 보신 것처럼" 10 s)보다 충분히 길고, 세션 전체는 디스크 로그가 보관한다. |
| 로그 큐 (T7) | 4,096 레코드 | 수 MB | 디스크 쓰기 지연을 흡수. |

### 9.3 백프레셔 정책 [설계안]

| 위치 | 상황 | 정책 | 기록 | 이유 |
|------|------|------|------|------|
| `FrameQueue` 가득 참 | T2가 느림 | **가장 오래된 프레임 버림**(drop-oldest) | `frames_dropped.queue_full`, 버린 프레임 `seq` 범위 | 장면 판정은 최신 프레임이 중요하다. 목표는 이 카운터가 0이다. |
| 파일 재생에서 T1 디코딩 지연 | 디코딩이 실시간보다 느림 | 프레임을 버리지 않고 `late_ms` 기록 | `decode_late_ms` 히스토그램 | 파일 모드에서 버리면 평가 재현성이 깨진다. 늦음을 기록해 원인을 구분한다. |
| `OcrRequestQueue` 가득 참 | OCR이 느림 | **가장 오래된 요청 버림**, 그리고 장면이 바뀌면 이전 장면의 대기 요청은 즉시 취소(superseded) | `ocr_dropped.queue_full`, `ocr_dropped.superseded`, 해당 장면 `ocr_status=dropped` | 이미 사라진 화면의 OCR은 실시간 질의에 쓸모가 적다. 다만 버린 장면은 리포트에 `pipeline_gap`으로 남긴다. |
| 짧은 장면 | 안정되기 전에 다음 장면으로 바뀜 | OCR 요청 생성 안 함, `ocr_status=none` | `scenes_unstable` | 전환 애니메이션 중간 상태를 OCR하지 않는다. 짧게 스쳐 간 화면은 원래 내레이션 대상이 되기 어렵다. 단, 이 판단이 맞는지 평가에서 확인한다(R-6). |
| 변화 영역 재OCR | 전체 OCR 요청과 경합 | 전체 OCR 요청을 우선, 영역 요청은 큐에 전체 요청이 없을 때만 | `ocr_region_skipped` | 새 장면의 전체 OCR이 1초 목표의 대상이다. |
| ASR 지연 | 부분 디코딩이 스텝 주기를 넘김 | 1) 부분 디코딩 스텝을 건너뜀 → 2) final 디코딩은 항상 수행 | `asr_partial_skipped` | 부분 결과는 편의 기능이고 final이 비교 기준이다. |
| ASR 심각 지연 | 처리 대기 오디오가 `AudioRing`의 80%(24 s) 초과 | 가장 오래된 미처리 오디오를 건너뛰고 해당 구간을 gap으로 기록, 발화에 `degraded=true` | `asr_audio_skipped_ms` | 오디오 콜백을 막는 것은 금지(캡처 자체가 깨짐)이고 무한 대기는 실시간성을 잃는다. 건너뛴 구간은 리포트에서 `pipeline_gap`. |
| 로그 큐 가득 참 | 디스크 느림 | metrics 레코드는 버리고, 장면·발화·check 레코드는 블로킹 대기(최대 50 ms) 후 버림 | `log_dropped` | 리포트 재료가 되는 레코드를 우선 보존한다. |

### 9.4 성능 목표와 측정 방법

| ID | 목표 (초안) | 측정 방법 | 통과 기준 |
|----|-------------|-----------|-----------|
| P1 | 1080p 30fps 입력을 프레임 누락 없이 처리 | 10분 길이 1080p30 데모 영상을 `democue dev run --speed 1.0`으로 3회 재생 | `frames_dropped.queue_full = 0`, T2 처리 fps 평균 ≥ 29.9, T2 지연 p95 ≤ 20 ms |
| P2 | 장면이 안정된 뒤 1초 이내 OCR 결과 확보 | 같은 실행에서 안정 장면마다 OCR 완료 시각 − 안정 판정 시각(`dev bench`의 `ocr_latency_from_stable_ms`). 기준점이 장면 시작이 아닌 이유는 `docs/decisions/ocr-queue-p2.md` | p95 ≤ 1,000 ms, `ocr_dropped`/안정 장면 수 ≤ 1% (초안) |
| P3 | 발화 종료 후 3초 이내 비교 결과 확정 | 발화별 `asr_latency_ms` + 정렬·비교 시간. 발화 종료 시각은 VAD 판정이 아니라 오디오 에너지 기준 실제 무음 시작 시각으로 측정 | p95 ≤ 3,000 ms |
| P4 | 조회 명령 응답 | 30분 세션 동안 1 Hz로 `democue observe`를 실행하고, 외부에서 잰 실행 시간(프로세스 시작~종료)과 `meta.elapsed_ms`를 기록 | 외부 측정 p95 ≤ 50 ms |
| P5 | 자원 사용 | 프로세스 RSS, CPU 사용률 1 Hz 기록 | RSS 상한은 대상 하드웨어 결정 후 정함(D-1, D-4) |

- 측정 하드웨어를 리포트에 함께 기록한다(CPU 모델, 코어 수, GPU 유무, OS). 이유: 성능 수치는 하드웨어 없이 의미가 없다. 대상 하드웨어와 GPU 사용 여부는 D-4.
- P2·P3 미달 시 조정 순서: 다운스케일 해상도 → OCR 입력 크기 → 모델 크기 → 스레드 수. 각 조정 후 정확도 지표(10장)를 함께 다시 잰다.

### 9.5 측정 지표 로그

`<log_dir>/metrics.jsonl`에 1초마다 한 줄. [설계안]

| 필드 | 타입 | 설명 |
|------|------|------|
| `t_ms` | int64 | 세션 시각 |
| `fps.in` / `fps.vision` | float | 지난 1초 입력·처리 프레임 수 |
| `queue.frame` / `queue.ocr` / `queue.audio_pending_ms` | int | 큐 깊이(샘플 시점) |
| `latency.vision` | LatencyStats | 프레임당 T2 처리 시간 |
| `latency.ocr_det` / `latency.ocr_rec` / `latency.ocr_total` | LatencyStats | OCR 단계별 |
| `latency.scene_to_ocr` | LatencyStats | 장면 시작→OCR 완료 |
| `latency.asr_partial` / `latency.asr_final` | LatencyStats | ASR 디코딩 |
| `latency.speech_end_to_final` | LatencyStats | 발화 종료→final |
| `dropped.*` | int (누적) | 9.3절의 모든 버림 카운터 |
| `cpu_pct` / `rss_mb` | float | 프로세스 자원 |

이벤트 단위 로그(`scenes.jsonl`, `utterances.jsonl`, `intents.jsonl`, `checks.jsonl`, `drops.jsonl`)를 별도로 남긴다. 이유: 1초 집계만으로는 특정 장면이 왜 늦었는지 추적할 수 없다. `democue dev bench`는 이 파일들로 p50/p95/max 요약표를 출력한다.

### 9.6 데몬과 로컬 소켓 [설계안, 방식은 사용자 결정]

| 항목 | 설계 | 이유 |
|------|------|------|
| 소켓 종류 | 로컬 스트림 소켓(Unix 도메인 소켓). Windows 지원 시 구현은 D-1에 따름 | 네트워크 포트를 열지 않고, 같은 기기 안 통신이라 지연이 작다. |
| 메시지 형식 | 요청 한 줄 JSON `{"cmd": ..., "args": {...}}` → 응답 한 줄 JSON(8.1절 응답 봉투) | CLI는 받은 응답을 그대로 표준 출력에 쓰면 되므로 CLI 코드가 얇아진다. |
| 연결 단위 | 명령 실행 한 번 = 연결 한 번 | CLI가 매번 새로 뜨는 프로세스이므로 연결을 유지할 이유가 없다. |
| 동시 요청 | 데몬은 여러 연결을 동시에 받는다. 대기 명령은 처리 스레드를 점유하지 않고 EventBus 구독으로 기다린다 | `wait-change` 대기 중에도 `observe`가 바로 응답해야 한다. |
| CLI 강제 종료 | 연결이 끊기면 데몬은 해당 대기 구독만 해제하고 상태는 그대로 둔다 | 에이전트 셸 타임아웃(R-9)으로 CLI가 죽어도 세션이 깨지지 않아야 한다. |
| 접근 제한 | 소켓 파일 권한을 실행 사용자 전용으로 | 같은 기기의 다른 사용자가 세션을 조작하지 못하게 한다. |
| 데몬 띄우기·세션 찾기·동시 세션 | D-23의 남은 항목 | 요구사항에 없다. |

### 9.7 오프라인 분석 모드 [설계안]

실시간 모드와 같은 파이프라인을 쓰되, 실시간 제약이 없으므로 "버리기"를 "기다리기"로 바꾼다.

| 항목 | 실시간 모드 | 오프라인 분석 모드 | 이유 |
|------|-------------|-------------------|------|
| 입력 속도 | 실시간 캡처 또는 `speed=1.0` | `speed=max` (디코딩되는 대로) | 사후 분석은 빨리 끝나는 것이 좋고 실시간을 흉내 낼 이유가 없다. |
| `FrameQueue` 가득 참 | 가장 오래된 프레임 버림 | 생산자(T1)가 기다림 | 모든 프레임을 처리해야 장면 전환을 놓치지 않는다. |
| `OcrRequestQueue` | 오래된 요청 버림, 지나간 장면 요청 취소 | 버리지도 취소하지도 않음. 큐가 차면 T2가 자리가 날 때까지 기다린다. 안정 장면마다 OCR | 실시간 모드에서 `pipeline_gap`이 되던 장면도 모두 검사한다. |
| 짧은(불안정) 장면 | OCR 안 함 | 같음 | 전환 애니메이션 중간 상태를 OCR하지 않는다는 이유는 모드와 무관하다. |
| ASR | 밀리면 부분 디코딩 건너뜀·오디오 건너뜀 | 부분 디코딩 하지 않고 발화마다 final 디코딩만 | 부분 결과를 볼 사람(에이전트)이 실행 중에 없다. |
| 처리 완료 조건 | `stop` 호출 | 입력 끝 + 모든 큐가 빔 | |
| 성능 기준 | P1~P4 | `dropped_total = 0`(필수), 처리 속도 목표는 D-29 | 오프라인은 정확도 기준이 우선이다. |

- 백프레셔 정책은 세션 설정의 `backpressure = drop | block` 값 하나로 고른다. 이유: 처리 스레드 코드에 모드별 분기를 흩어 놓지 않고 큐 구현 한곳에서 정책을 바꾼다.
- 오프라인 모드에서도 `metrics.jsonl`과 이벤트 로그를 똑같이 남긴다. 이유: 같은 영상을 실시간 모드(`speed=1.0`)와 오프라인 모드로 돌려 결과 차이(실시간에서 버린 작업 때문에 놓친 불일치)를 비교할 수 있다. 이 비교는 10장 평가에도 쓴다.

---

## 10. 평가 계획

### 10.1 평가 데이터

| 세트 | 만드는 방법 | 정답 |
|------|-------------|------|
| E0 정상 | 내용이 맞는 정상 데모 영상(수량·길이는 D-18) | 불일치 없음. 오탐률 측정 기준선 |
| E1 지연 | E0의 오디오를 +3 s, +5 s, +10 s 밀기(그리고 −방향) [확정 값 3/5/10 s] | 밀린 구간의 비교 대상 발화 전부가 `content_sync` 문제, `cause = screen_timing` 또는 `tts(timing)` |
| E2 셔플 | E0을 발화 경계로 구간 분할 후 오디오 구간 순서를 섞기 [확정] | 원래 위치를 벗어난 구간이 문제. DTW 오프셋으로도 검출 |
| E3 TTS 변형 | 의도 텍스트 일부 단어를 바꿔(치환·삭제) TTS로 합성해 원 오디오 대체 | `speech_fidelity` 문제, `cause = tts`. 요구사항의 ①/② 분리 검증용 [설계안] |
| E4 화면 내부 모순 | 모순이 있는 화면 캡처(실제 사례 또는 앱 데이터 조작) | `internal_consistency` 항목 |
| R1 실제 사례 | 실제 에이전트 녹화 영상에서 사람이 찾은 불일치 목록 [확정] | 사람 라벨 |

합성 시 정답은 `ground_truth.jsonl`(발화별 `{t_start_ms, t_end_ms, expected_type, expected_cause}`)로 함께 생성한다.

### 10.2 지표

| 지표 | 정의 |
|------|------|
| 검출률(Recall) | 정답 문제 발화 중 도구가 같은 `type`으로 보고한 비율. 시간 일치 기준: 보고 시각이 정답 구간 ±1 s 안 |
| 오탐률 | E0에서 비교 대상 발화 중 문제로 보고된 비율. 보조로 분당 오탐 수 |
| 정밀도(Precision) | 보고 중 정답과 일치한 비율 |
| 원인 정확도 | 맞게 검출한 항목 중 `cause`가 정답과 같은 비율 |
| 비교 대상 아님 정확도 | 인트로 등 라벨된 구간 중 `comparable=false` 비율, 그리고 반대 방향 오분류율 |
| 지연 | 9.4절 P2, P3 |
| 밀림량별 곡선 | 3 s/5 s/10 s 각각의 검출률. 허용 범위(7.4절)와의 관계를 보여 준다 |

- 3 s 밀림은 `none` 허용 범위(±1 s) 밖이므로 검출 대상이지만, 같은 화면이 3 s 이상 유지되는 구간에서는 원리적으로 검출할 수 없다. 이런 발화는 "검출 불가능" 라벨로 분리해 지표에서 따로 보고한다. 이유: 도구 결함과 데이터 특성을 섞지 않기 위해서다.
- 목표 수치(예: 5 s 이상 밀림 검출률, 오탐률 상한)는 요구사항에 없으므로 D-18에서 정한다.
- 오탐률 상한 (2026-12-04 사용자 결정): 비교 ②의 오탐률은 5% 이하로 둔다. 실제 시연 정상 문장(지금 94개 중 4개 이하)과 합성 세트 정상 문장(162개 중 8개 이하) 둘 다에 적용한다. 분석은 끝없이 다듬을 수 있으므로 이 선에 닿으면 개선을 멈춘다. 검출률 목표는 아직 정하지 않았다.

### 10.3 실제 사례 비교 (R1)

1. 사람이 영상을 보고 불일치를 `{t_ms, 설명, type}`으로 기록한다.
2. 도구 리포트와 시간(±2 s)·type으로 매칭한다.
3. 세 범주로 분류: 둘 다 찾음 / 사람만 찾음(도구 미검출 원인 분석: OCR 누락, 허용 범위, 내용어 추출) / 도구만 찾음(사람 재확인 후 오탐 또는 사람이 놓친 문제로 분류).
4. 범주별 원인을 표로 남겨 다음 반복의 개선 대상으로 삼는다.

### 10.4 실시간 모드와 오프라인 모드 비교

같은 합성 세트(E1~E4)를 `speed=1.0` 실시간 모드와 `democue analyze`로 각각 돌려 검출률 차이를 기록한다. 실시간 모드에서만 놓친 항목은 백프레셔로 버린 작업(`pipeline_gap`) 때문인지 확인한다. 또 같은 영상을 완성 영상 입력과 별도 TTS 입력으로 각각 분석해 ASR 단어 오류율과 비교 ① 오탐률 차이를 기록한다(R-16).

### 10.5 단위 평가

| 대상 | 방법 | 지표 |
|------|------|------|
| OCR | 데모 화면 캡처에 사람이 정답 글자 라벨 | 문자 오류율(CER), 블록 검출 재현율 |
| 장면 전환 | 영상에 전환 시각 라벨 | 전환 검출 정밀도·재현율(±3 프레임 허용) |
| ASR | 대본이 있는 TTS 오디오 | 단어 오류율, 단어 타임스탬프 오차 p95 |
| 정합성 검사 | E4 | 규칙별 정밀도·재현율 |

평가 도구(구현 방식 D-26)와 데이터는 `eval/`에 두고, 같은 입력·설정이면 같은 결과가 나오도록 설정 해시를 결과에 기록한다.

---

## 11. 디렉터리 구조와 빌드 방법

### 11.1 디렉터리 구조 [설계안]

```
DemoCue/
├── CMakeLists.txt
├── CMakePresets.json            # debug / release / bench 프리셋
├── vcpkg.json 또는 conanfile.*  # D-4 패키지 관리 도구
├── docs/
│   ├── design.md                # 이 문서
│   └── decisions/               # 결정 기록(ADR), D-n 결정 시 추가
├── src/                         # 제품 코드. 모듈마다 include/, src/, tests/
│   ├── engine/
│   │   ├── include/democue/         # 공개 헤더 (인터페이스, 데이터 구조)
│   │   │   ├── types.h              # SceneState, Utterance, ...
│   │   │   ├── engine.h
│   │   │   ├── sources.h            # VideoSource, AudioSource
│   │   │   ├── ocr.h                # OcrEngine
│   │   │   └── metrics.h
│   │   ├── src/
│   │   │   ├── core/                # SessionClock, 큐, 프레임 풀, EventBus
│   │   │   ├── input/               # file_video, live_video, file_audio, loopback_audio
│   │   │   ├── vision/              # scene_detector, motion, change_region, subtitle, keyframe
│   │   │   ├── ocr/                 # dbnet, paddle_rec, opencv_dnn_engine, ort_engine
│   │   │   ├── audio/               # audio_ring, resampler, vad
│   │   │   ├── asr/                 # whisper_worker, script_aligner
│   │   │   ├── store/               # state_store, session_log
│   │   │   └── metrics/
│   │   └── tests/                   # GoogleTest
│   ├── cli/                         # democue 바이너리 (에이전트용 명령 + dev 명령)
│   ├── protocol/                    # CLI와 데몬이 함께 쓰는 명령 정의, 검증, 응답 봉투, 소켓 경로
│   ├── daemon/                      # democued 바이너리 (상주 데몬 + dev 명령, D-23)
│   ├── shared/                      # 여러 모듈이 함께 쓰는 enum 이름 표와 상수 (std만)
│   └── compare/                     # 비교 계층(C++): normalize, align, scoring, consistency, report, rag(2단계)
├── schemas/                     # 8장 응답 JSON Schema 파일 (출력 검증 테스트용)
├── config/
│   ├── default.yaml             # 임계값, 버퍼 크기, 허용 범위
│   ├── lexicon/                 # 불용어, 지시 표현, 상태어 사전
│   └── rules/                   # 화면 내부 정합성 규칙 (D-10)
├── models/                      # .gitignore. 다운로드 스크립트만 커밋
├── eval/
│   ├── synth/                   # 합성 데이터 생성 (구현 방식 D-26)
│   ├── datasets/                # .gitignore. 매니페스트만 커밋
│   └── ground_truth/            # 정답 라벨 형식 정의
└── scripts/                     # 모델 다운로드, 벤치 실행
```

- 공개 헤더와 구현 분리 이유: CLI·비교 계층·테스트가 같은 인터페이스만 보게 해서 구현 교체(OCR 런타임 등)가 다른 곳에 번지지 않게 한다.
- 모델 파일을 커밋하지 않는 이유: 수십~수백 MB 바이너리는 저장소를 무겁게 만든다. 해시가 적힌 매니페스트와 다운로드 스크립트만 둔다.

### 11.2 빌드 방법 (명령 수준)

```
# C++ 엔진, CLI, 테스트
cmake --preset release
cmake --build --preset release
ctest --preset release

# 모델 다운로드
scripts/fetch_models.*       # 해시 검증 포함

# 개발용 실행
democue dev run --video demo.mp4 --out ./sessions

# 에이전트용 실행 예
democue start --video-kind file --video demo.mp4 --audio-kind from_video
democue observe
democue stop
```

빌드 산출물은 `democue` 바이너리 하나다. 데몬은 같은 바이너리가 `start` 시 백그라운드 모드로 실행하는 형태를 기본안으로 보되, 띄우는 방식은 D-23의 남은 항목이다.

| 의존성 | 용도 | 비고 |
|--------|------|------|
| OpenCV (core, imgproc, videoio, dnn) | 영상 처리, OCR 추론 | [확정] |
| ONNX Runtime C++ | OCR 대체 런타임 | OpenCV dnn 실패 시 [확정] |
| whisper.cpp | ASR | [확정] |
| GoogleTest | C++ 테스트 | [확정] |
| JSON 라이브러리(C++) | CLI 출력, 세션 로그 | 선택은 D-4 패키지 관리 도구 결정과 함께 |
| CLI 인자 파서(C++) | `democue` 명령 | 표준 라이브러리로 직접 쓸지 포함해 D-4와 함께 |
| 오디오 캡처 라이브러리 | 루프백 | D-1 |
| 영상·오디오 파일 디코딩 | 파일 재생 오디오 | D-14 |
| 로컬 소켓 | 엔진-CLI 통신 | OS 소켓 API 직접 사용 또는 네트워킹 라이브러리, D-4와 함께 결정 |

## 12. 개발 단계와 단계별 완료 기준

요구사항의 개발 순서를 따르며, 각 단계의 완료 기준을 측정 가능하게 적었다.

| 단계 | 내용 | 완료 기준 | 산출물 |
|------|------|-----------|--------|
| 1 | 한글 OCR 검증 (구성 전체의 성패 결정) | ① 데모 화면 캡처 최소 20장(초안)에 정답 라벨 ② DBNet + PaddleOCR 한국어 rec가 OpenCV dnn 또는 ORT에서 동작 ③ CER, 블록 재현율, 장당 처리 시간(p50/p95)을 표로 기록 ④ 계속 진행 여부를 D-20 기준으로 판정 | `democue dev ocr`, `docs/decisions/ocr-validation.md` |
| 2 | 파일 재생 입력 + 프레임 버퍼 + OpenCV 처리 스레드, fps 측정 | P1 통과(10분 1080p30, drop 0, T2 p95 ≤ 20 ms), 장면 전환 라벨 대비 정밀도·재현율 기록 | `FileVideoSource`, `VisionWorker`, `metrics.jsonl` |
| 3 | OCR 비동기 큐, 지연 측정 | P2 측정 결과 기록, 백프레셔 카운터 동작을 인위적 지연 주입 테스트로 확인(GoogleTest) | `OcrWorker`, `OcrRequestQueue` |
| 4 | 오디오 캡처 + whisper.cpp 스트리밍 + 대본 정렬 | 파일 오디오로 단어 오류율·타임스탬프 오차 기록, P3 중 ASR 부분 측정, 비교 ① 단위 테스트(치환·삭제·삽입·숫자 읽기) 통과 | `AsrWorker`, `ScriptAligner` |
| 5 | 장면-발화 정렬, 일치 점수, 화면 내부 정합성 검사, 오프라인 분석 | E0/E1/E2/E3/E4 합성 세트로 10.2절 지표 첫 측정, 요구사항의 두 예시(도착 내레이션, 급가속 2회)를 재현한 테스트 통과, `democue analyze`가 완성 영상 입력과 별도 TTS 입력 모두에서 `dropped_total = 0`으로 리포트 출력 | `align`, `scoring`, `consistency`, `analyze` |
| 6 | 상주 엔진 + CLI 에이전트 명령 (원래 "pybind11 + MCP 서버" 단계를 대체) | 명령 7개 모두 출력이 8장 JSON Schema 검증 테스트 통과, 종료 코드·에러 코드별 테스트, `wait-change` 대기 중 `observe` 동시 실행 테스트, P4 통과 | `cli`, 데몬 소켓 서버(9.6절), `compare` |
| 7 | 실시간 화면 캡처 입력 전환, 실제 에이전트 녹화 테스트 | 실시간 입력으로 P1~P3 재측정, 실제 에이전트로 녹화 1회 이상 완료 후 R1 비교 | `LiveVideoSource`, `LoopbackAudioSource`, 녹화 결과 리포트 |
| 8 | (2단계) 저장소 비교, 리포트 고도화 | 리포트 항목의 `code_evidence`에 `파일:줄번호` 출력, 근거 정확도 측정 방법은 D-17과 함께 정함 | `rag` |

---

## 13. 위험 요소와 대응

| ID | 위험 | 영향 | 조기 신호 | 대응 |
|----|------|------|-----------|------|
| R-1 | 한글 UI OCR 정확도 부족(작은 글씨, 아이콘 옆 글자, 다크 모드) | 비교 ②와 정합성 검사 전체가 무너짐 | 1단계 CER이 기준(D-20) 미달 | 1단계를 먼저 하는 이유. 전처리(업스케일, 대비 보정), 입력 해상도 조정, 모델 버전 비교(D-12). 미달이 계속되면 D-20의 대안(다른 OCR 엔진) 검토 |
| R-2 | OCR 처리 시간이 1초 목표 초과 | 실시간 질의에 화면 정보가 늦음 | 3단계 `latency.scene_to_ocr` p95 | 변화 영역 부분 OCR, 검출 입력 크기 축소, OcrWorker 2개(D-11), GPU 사용(D-4) |
| R-3 | OpenCV dnn이 DBNet/PaddleOCR ONNX 연산자를 지원하지 않음 | 런타임 교체 필요 | 1단계 모델 로드 실패 | 요구사항대로 ONNX Runtime C++로 대체. 인터페이스 분리로 영향 범위를 OcrEngine 구현으로 제한 |
| R-4 | whisper.cpp 지연이 3초 목표 초과 | 비교 결과 확정 지연 | 4단계 `latency.speech_end_to_final` | 모델 크기 축소(D-5), 하드웨어 가속(D-4), VAD 무음 판정 시간 조정 |
| R-5 | whisper 단어 타임스탬프 오차 | 지연·겹침 측정과 허용 범위 판정 오차 | 4단계 타임스탬프 오차 p95 | 오디오 수준 강제 정렬 도입(D-6), 허용 범위에 오차 반영 |
| R-6 | 짧은 장면·애니메이션 화면에서 OCR 누락 | 그 구간 비교 불가 | `scenes_unstable`, `ocr_dropped` 비율 | `pipeline_gap` 보고로 "검사 못 함"을 명시, 안정 판정 시간 조정 |
| R-7 | OS별 화면·오디오 캡처 차이(권한, API, 루프백 장치 부재) | 7단계 지연 | 대상 OS 미결정 | 파일 재생 모드로 1~6단계를 OS 무관하게 진행, 캡처는 인터페이스 뒤 구현체로 분리. 대상 OS는 D-1 |
| R-8 | 글자 없는 화면(지도, 그래프, 이미지)과 내레이션 비교 불가 | 비교 대상 아님이 늘어 검출 범위 축소 | `no_screen_text` 비율 | 범위 밖으로 두고 비율을 리포트에 표시. VLM 도입은 원칙(도구 내 LLM 최소화)과 충돌하므로 별도 결정 필요(D-21) |
| R-9 | 에이전트 실행 환경의 셸 명령 타임아웃이 대기 명령 최대 대기보다 짧음 | 대기 명령이 중간에 강제 종료됨 | 6단계 테스트 | 최대 대기 60 s 제한, 실행 환경별 타임아웃 확인 후 조정. 강제 종료돼도 엔진 상태가 깨지지 않게 요청 처리를 CLI 프로세스 수명과 분리 |
| R-10 | 세션 시계와 에이전트 벽시계 차이(같은 기기라도 TTS 재생 버퍼 지연) | `delay_ms`에 일정한 오프셋 | E0에서 `delay_ms` 중앙값이 0에서 벗어남 | 세션 시작 시 벽시계 대응 기록, 평가에서 일정 오프셋 측정 후 보정값 설정 |
| R-11 | 화면에 자막이 있으면 비교 ②가 항상 일치로 나옴 | 오탐이 아니라 미검출 | 자막 블록이 matched_terms를 대부분 차지 | 자막 박스 검출과 `role=subtitle` 제외(5.3절), 자막 존재 여부 D-15 |
| R-12 | 한국어 숫자 읽기·띄어쓰기 차이로 비교 ① 오탐 | TTS 문제로 잘못 분류 | E0에서 `substituted`가 숫자 토큰에 몰림 | 7.1절 정규화, 단위 테스트 셋 |
| R-13 | 의미는 맞지만 단어가 다른 내레이션(바꿔 말하기) | 비교 ② 점수 낮게 나와 오탐 | R1 "도구만 찾음" 중 해당 사례 비율 | 1차 점수 방식 결정(D-8)에서 의미 유사도 옵션 검토. 도구는 증거를 주고 최종 판단은 에이전트 |
| R-14 | CLI 매 호출 기동 비용(프로세스 생성, 런타임 초기화, 엔진 연결)이 조회 예산을 잠식 | P4 미달 | P4 측정에서 `meta.elapsed_ms`와 외부 측정 차이가 큼 | CLI는 모델·OpenCV를 로드하지 않는 얇은 클라이언트로 유지(`cli`가 엔진 라이브러리에 링크되지 않게 빌드 대상 분리), 6단계에서 기동 시간 실측 |
| R-15 | 상주 엔진이 비정상 종료되거나 남아 있음(고아 프로세스, 남은 소켓·잠금 파일) | 다음 `start` 실패, 자원 점유 | `ENGINE_UNREACHABLE`, `SESSION_ALREADY_RUNNING` 빈발 | D-23 남은 항목에서 데몬 생존 확인(연결 시도 실패 시 소켓 파일 정리)과 종료 방법을 함께 설계 |
| R-16 | 완성 영상의 오디오에 앱 효과음·배경음이 섞여 ASR 정확도가 떨어짐 | 비교 ① 오탐(TTS 문제로 잘못 분류) | 10.4절 비교에서 완성 영상 입력의 단어 오류율이 별도 TTS 입력보다 큼 | 별도 TTS 오디오 입력 권장, VAD 방식(D-13) 재검토, 신뢰도 낮은 발화는 `cause=unknown`으로 |
| R-17 | 오프라인 분석에서 대본이 없거나 시각이 없음 | 비교 ①을 못 하거나 지연을 못 잼 | `input.script`가 `none`/`text_only` | 대본 형식 D-27, 실시간 모드로 녹화했다면 그 세션의 의도 기록을 재사용하는 선택지 검토 |

---

## 14. 결정 필요 사항

요구사항에 없어서 임의로 정하지 않은 항목이다. 각 항목에 선택지, 장단점, 결정 시점(어느 단계 전까지 필요한지)을 적었다. "권장"은 판단 보조용 의견이며 확정이 아니다.

### D-1 대상 OS

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. macOS 우선 | 현재 개발 기기에서 바로 검증 가능. ScreenCaptureKit이 화면과 시스템 오디오를 함께 캡처 가능 | 화면 기록 권한 처리 필요. Linux CI에서 캡처 테스트 불가 |
| B. Windows 우선 | WASAPI 루프백으로 시스템 오디오 캡처가 표준 기능. 데모 녹화 도구(OBS) 사용자층이 넓음 | 개발 기기와 다르면 테스트 환경 별도 필요 |
| C. Linux 우선 | CI·컨테이너 친화적, 재현성 좋음 | 데스크톱 앱 데모 대상과 거리가 있을 수 있음, PipeWire/X11/Wayland 분기 |
| D. 크로스플랫폼(캡처만 OS별 구현) | 포트폴리오 범위 넓음 | 7단계 작업량이 OS 수만큼 늘어남 |

- 결정 시점: 7단계 전(1~6단계는 파일 재생으로 OS 무관). 단, 개발 환경 OS는 2단계 전에 필요.
- 참고: 대상 OS가 정해져야 P5 자원 상한과 하드웨어(D-4)를 정할 수 있다.

### D-2 화면 캡처 방식

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. OBS 가상 카메라 | OS 공통으로 `cv::VideoCapture`로 받을 수 있어 구현이 단순. 녹화와 캡처가 같은 화면 | OBS 실행 필요, 가상 카메라 해상도·fps 설정 의존, 프레임 타임스탬프 정확도가 낮을 수 있음 |
| B. OS 캡처 API(ScreenCaptureKit / Windows.Graphics.Capture / PipeWire) | 지연 낮음, 정확한 타임스탬프, 창 단위 캡처 가능 | OS별 구현, 권한 처리 |
| C. A를 기본, B는 선택 구현 | 빠르게 7단계 도달, 포트폴리오에 B를 추가 가능 | 두 경로 유지 |

- 결정 시점: 7단계 전.

### D-3 TTS 엔진과 오디오 경로

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. 클라우드 TTS(에이전트가 호출, 로컬 재생) | 음질 좋음, 한국어 자연스러움 | 네트워크 지연이 `delay_ms`에 섞임, 비용 |
| B. 로컬 TTS | 지연 예측 가능, 오프라인 | 한국어 품질 편차 |
| C. OS 내장 TTS | 설치 불필요 | 음질 낮음, OS별 차이 |

- 추가 결정: 시스템 전체 루프백 vs TTS 전용 가상 오디오 장치. 전용 장치는 앱 효과음·알림음이 ASR에 섞이지 않는 장점이 있고, 설정이 하나 늘어난다.
- 결정 시점: 4단계 전(오디오 경로), 7단계 전(엔진).

### D-4 패키지 관리 도구와 대상 하드웨어

**패키지 관리 도구**

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. vcpkg (manifest 모드) | CMake 통합이 단순, OpenCV·ONNX Runtime·GoogleTest 포트 제공 | OpenCV 빌드 옵션(dnn, videoio 백엔드) 조정이 feature 단위로 제한, 첫 빌드 시간 김 |
| B. Conan 2 | 빌드 옵션 세밀 조정, 바이너리 캐시 | 설정 파일·프로파일 학습 비용 |
| C. 시스템 패키지(Homebrew 등) + find_package | 빠른 시작 | 재현성 낮음, 포트폴리오 빌드 재현에 불리 |

- whisper.cpp는 두 도구 모두 서브모듈 또는 FetchContent로 넣는 방안을 함께 검토해야 한다.
- 결정 시점: 1단계 전.

**대상 하드웨어 / GPU 사용**: CPU만 / Apple Silicon 가속(Metal·Core ML) / CUDA. 성능 목표 P1~P3의 통과 가능성이 여기에 달려 있다. 결정 시점: 3단계 전.

### D-5 Whisper 모델 크기

| 선택지 | 장점 | 단점 |
|--------|------|------|
| 작은 모델(tiny/base) | 지연 짧음 | 한국어 정확도 낮음 → 비교 ① 오탐 증가 |
| 중간 모델(small/medium) | 균형 | 하드웨어에 따라 3초 목표 위험 |
| 큰 모델(large 계열, 양자화 포함) | 정확도 높음 | 지연·메모리 큼 |

- 결정 방법: 4단계에서 후보별 단어 오류율과 `speech_end_to_final` p95를 측정해 P3를 만족하는 가장 정확한 모델 선택.
- 결정 시점: 4단계 중.

### D-6 대본 활용(강제 정렬) 방식

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. 텍스트 정렬만(ASR 결과 ↔ 대본 편집 거리) | 추가 모델 없음, 구현 단순 | 타임스탬프 정밀도는 whisper에 의존 |
| B. A + whisper 프롬프트에 대본 주입 | 고유명사·도메인 용어 인식 향상 | 실제 오독을 대본 쪽으로 보정해 버려 비교 ① 검출을 가릴 위험 |
| C. 오디오 수준 강제 정렬(CTC 정렬 모델) 추가 | 단어 타임스탬프 정밀, 대본 단어 단위로 누락 검출 | 한국어 정렬 모델 필요, 의존성·지연 증가 |
| D. 이중 디코딩(프롬프트 없음 + 있음) 비교 | B의 위험을 줄이면서 이점 확보 | ASR 연산 2배 |

- 권장: A로 시작하고, 4단계 측정에서 고유명사 오류가 많으면 D, 타임스탬프 오차가 크면 C 검토.
- 결정 시점: 4단계.

### D-7 한국어 정규화 범위 → 확정: 숫자는 직접 만든 규칙, 내용어는 Kiwi

- **숫자**: 한자어 수·고유어 수·단위 결합을 직접 만든 규칙으로 통일한다(`src/compare/src/numbers.cpp`).
- **형태소**: Kiwi 0.25.0(Apache-2.0)을 도입한다 (2026-12-01, 사용자 결정). 내용어에서 뗄 조사를 Kiwi의 품사 태그로 찾는다(7.3). 조사 목록으로 짐작하던 방식은 지웠다.
- 태깅은 데몬이 분석 시점에 하고 세션 로그에 남긴다. CLI는 Kiwi를 링크하지 않는다(R-14).
- 근거, 비용(모델 104 MB, 메모리 약 470 MB 증가), 포트와 모델 위치는 `docs/decisions/D-07-kiwi.md`.

### D-8 1차 점수 계산 방식과 임계값

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. 내용어 퍼지 매칭 + IDF 가중(7.6절 기본안) | 설명 가능(근거 단어 제시), 추가 모델 없음, 빠름 | 바꿔 말하기에 약함(R-13) |
| B. 문장 임베딩 유사도(로컬 임베딩 모델) | 바꿔 말하기 대응 | OCR 조각 텍스트에 대한 임베딩 품질 불확실, 근거 제시가 약함, 모델 의존성 |
| C. A + B 가중 결합 | 두 장점 | 가중치 튜닝 필요, 복잡도 |
| D. BM25 계열 검색 점수 | 정보 검색 표준, 구현 쉬움 | OCR 오인식에 약함(정확 일치 기반) |

- 임계값(`T_cov`, `T_delay`, `T_sync`, `T_term`, `T_word`) 결정 방식: 평가 세트에서 ROC로 정할지, 고정값을 둘지. 
- 리포트용 전체 정렬: 단조 DTW(7.7절) vs 순서 제약 없는 매칭. 단조 DTW는 셔플 검출에 유리하고, 실제로 화면을 되돌아가는 데모에는 불리하다.
- 권장: A로 시작해 R1 결과에서 바꿔 말하기 오탐이 일정 비율을 넘으면 C 검토. 도구 원칙(근거 제시)에 A가 가장 잘 맞는다.
- 결정 시점: 5단계.

### D-9 메모리 보관 시간(`retention_s`)

| 선택지 | 장점 | 단점 |
|--------|------|------|
| 짧게(60~120 s) | 메모리 작음 | 에이전트가 조금 전 구간을 다시 물으면 `RANGE_EVICTED` |
| 중간(600 s, 초안) | 대부분의 되돌아보기 처리 | 데모가 길면 앞부분은 디스크 조회 필요 |
| 세션 전체 | 단순 | 장시간 세션에서 메모리 증가(장면당 데이터는 작아 영향은 제한적) |

- 결정 시점: 6단계 전. 예상 데모 길이 정보가 있으면 판단이 쉬워진다.

### D-10 화면 내부 정합성 규칙 정의 방식

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. 범용 규칙만(수량 vs 목록 항목 수, 배타 상태어 사전) | 앱마다 설정 불필요 | 앱 고유 의미(어떤 요약이 어떤 목록과 대응하는지)를 모름 → 오탐·미검출 |
| B. 앱별 규칙 파일(라벨 대응, 배타 상태 집합, 위치 힌트) | 정확도 높음 | 앱마다 작성 비용 |
| C. A 기본 + B로 확장 | 점진적 | 두 경로 유지 |
| D. 에이전트가 세션 시작 시 규칙 전달 | 대상 앱을 아는 에이전트가 정의 | 도구 인자 복잡도 증가 |

- 구현은 C++ `src/compare/consistency` 모듈(D-24 확정).
- 결정 시점: 5단계 전.

### D-11 OcrWorker 개수

1개(순서 보장, 단순) vs 2개 이상(처리량 증가, 모델 메모리 배수, CPU 경합으로 T2 지연 위험). 3단계 측정 후 결정.

### D-12 OCR 모델 버전

PaddleOCR 한국어 인식 모델과 DBNet 검출 모델의 구체 버전(세대별 정확도·속도·ONNX 변환 호환성 차이). 1단계에서 후보 2개 이상을 같은 라벨셋으로 비교해 결정.

### D-13 VAD 방식

| 선택지 | 장점 | 단점 |
|--------|------|------|
| 에너지 기반 | 의존성 없음, 빠름 | 배경음·효과음에 약함 |
| whisper.cpp 내장 VAD 기능 | 추가 통합 최소 | 사용 가능한 버전·옵션 확인 필요 |
| 별도 VAD 모델(예: 신경망 VAD, ONNX) | 정확 | 의존성 추가 |

- TTS 전용 오디오 장치(D-3)를 쓰면 에너지 기반으로도 충분할 수 있다. 결정 시점: 4단계.

### D-14 미디어 디코딩 라이브러리

파일 재생 오디오 트랙 디코딩: FFmpeg 라이브러리 직접 연동 / 사전 변환(오디오를 WAV로 추출) / OpenCV videoio의 오디오 지원 사용. 사전 변환은 단순하지만 "같은 파일을 실제 속도로" 흘려보내는 요구에서 영상·오디오 동기 관리가 두 파일로 나뉜다. 결정 시점: 2단계.

### D-15 영상 안 자막 존재 여부

녹화 영상에 내레이션 자막이 화면에 찍히는지. 찍힌다면 자막 박스 검출(5.3절)이 필수가 되고, 자막 OCR을 "실제로 나온 말"의 보조 증거로 쓸 수도 있다. 찍히지 않는다면 자막 검출은 생략 가능. 결정 시점: 2단계.

### D-16 비교 대상 아님 판정 방식

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. 에이전트 힌트만(`comparable_hint`) | 정확, 단순 | 에이전트가 빠뜨리면 인트로가 불일치로 보고됨 |
| B. 자동 규칙만(내용어 없음, 화면 글자 없음 등) | 에이전트 부담 없음 | 진짜 불일치를 "비교 대상 아님"으로 숨길 위험(7.5절) |
| C. A 우선 + 보수적 자동 규칙(7.5절의 2·3번만) | 균형 | 인트로가 화면 글자와 내용어를 가질 때는 미분류 |
| D. 세션 시작 시 대본 전체에 구간 라벨을 받음 | 사전 확정 | 인자 복잡도, 대본 변경 시 불일치 |

- 결정 시점: 5단계 전.

### D-17 (2단계) 저장소 RAG 구성

- 인덱싱 단위(파일/함수/문자열 리소스), 임베딩 모델(로컬/원격), 벡터 저장소, UI 문자열 리소스 파일 우선 검색 여부, 근거 정확도 평가 방법.
- 원칙 충돌 확인: RAG 검색은 LLM 호출 없이 가능하지만, "기능 주장이 코드에 근거가 있는지" 판정은 의미 판단이다. 도구가 검색 결과(후보 `파일:줄번호`와 점수)만 주고 판정은 에이전트에 맡길지 결정 필요.
- 결정 시점: 8단계 전.

### D-18 평가 데이터 규모와 목표 수치

- 정상 데모 영상 수와 총 길이, 실제 사례(R1) 수집 규모.
- 목표 수치 예시(제안, 미확정): 5 s 이상 밀림 검출률, E0 오탐률 상한, 원인 정확도 하한. 요구사항에 수치가 없으므로 첫 측정(5단계) 후 기준선을 보고 정하는 방법과, 지금 목표를 정하고 설계를 맞추는 방법 중 선택.
- 결정 시점: 5단계 전(데이터), 5단계 첫 측정 후(목표).

### D-19 (삭제됨)

Python 패키징 항목이었으나 D-24에서 Python을 쓰지 않기로 확정되어 없어졌다. 번호는 이전 판과 대조하기 쉽게 비워 둔다.

### D-20 1단계 OCR 검증의 통과 기준과 대안

- 통과 기준 예시(미확정): 데모 화면 기준 CER 상한, 주요 UI 문구(버튼·상태어) 블록 재현율 하한, 장당 처리 시간 상한.
- 미달 시 대안: 전처리·해상도 조정으로 재시도 / 다른 PaddleOCR 세대 모델 / 다른 OCR 엔진 검토(요구사항의 기술 구성 변경이므로 별도 승인 필요).
- 결정 시점: 1단계 시작 전.

### D-21 글자 없는 화면 처리

R-8 관련. 범위 밖 유지 / OpenCV 기반 단순 특징(색, 레이아웃 해시)으로 "같은 화면인지"만 비교 / VLM 도입(도구 내 LLM 최소화 원칙과 충돌). 결정 시점: R1 결과에서 `no_screen_text` 비율 확인 후.

### D-22 측정 지표의 CLI 노출 여부

지표를 로그 파일로만 남길지, 별도 명령(예: `democue metrics`)으로 에이전트에 노출할지. 노출하면 에이전트가 "지금 OCR이 밀려 있으니 기다린다" 같은 판단을 할 수 있지만 명령 수가 늘어난다. 현재 초안은 `democue stop` 응답에 요약만 포함. 결정 시점: 6단계 전.

### D-23 상주 엔진과 CLI의 연결 방식 → 확정: 상주 데몬 + 로컬 소켓

- **결정**: 상주 데몬 + 로컬 소켓 (2026-11-28, 사용자 결정). 이유: 실시간으로 버퍼를 조회하고 대기 명령을 이벤트로 처리해야 한다. 설계는 9.6절.
- 검토했던 다른 선택지: localhost HTTP(포트 충돌·포트 노출), 파일 기반 교환(대기·의도 등록이 폴링이 됨), 장기 실행 단일 프로세스(한 번 실행하고 끝나는 CLI 사용 방식과 맞지 않음).

남은 하위 항목:

| 항목 | 선택지 | 장단점 |
|------|--------|--------|
| 데몬을 누가 띄우는지 | A. `democue start`가 같은 바이너리를 백그라운드 데몬으로 띄움 / B. 사람이 `democue serve`를 먼저 실행 | A는 에이전트가 명령 하나로 시작 가능하지만 데몬화·고아 정리 코드가 필요. B는 단순하지만 에이전트가 단독으로 시작할 수 없음 |
| 소켓 위치와 세션 찾기 | A. 사용자 런타임 디렉터리의 고정 경로 / B. 세션별 소켓 + 마지막 세션 기록 파일 / C. 환경 변수로 지정 | A는 단순하지만 동시 세션 불가. B는 여러 세션 가능하지만 기록 파일 관리 필요. C는 에이전트가 환경 변수를 넘겨야 함 |
| 동시 세션 | 한 번에 하나 / 여러 개 | 하나면 단순. 여러 개면 데모 여러 개를 병렬 녹화 가능하지만 자원 경합 |
| Windows 지원 방식 | Unix 도메인 소켓(최근 Windows에서 지원) / named pipe | D-1 대상 OS가 정해진 뒤 결정 |

결정 시점: 6단계 전.

### D-24 Python 계층과 pybind11 → 확정: 사용하지 않음, 전부 C++

- **결정**: Python 계층, pybind11, MCP SDK를 쓰지 않는다. 정렬·점수·정합성 검사·리포트도 C++로 구현한다 (2026-11-28, 사용자 결정).
- 이유: 단일 바이너리, CLI 기동 비용 최소화, 한국어 정규화를 한 언어로만 구현, C++ 중심 포트폴리오 목적과 일치.
- 감수하는 점: 점수식·규칙을 바꿀 때 다시 빌드해야 한다. 임계값·사전·규칙은 `config/`의 설정 파일로 빼서 빌드 없이 조정할 수 있게 한다(S10).
- 예외 (2026-12-02, 사용자 결정): 학습된 모델을 ONNX로 내보내는 도구는 Python으로 `scripts/`에 둔다. 모델은 PyTorch로 공개되므로 변환에는 PyTorch가 필요하다. 런타임(데몬, CLI)은 ONNX Runtime만 쓰고 Python을 부르지 않는다(`decisions/picture-encoder.md`).

### D-25 에이전트가 명령 사용법을 아는 방법

MCP는 도구 목록과 인자 스키마를 클라이언트에 자동으로 알려 주지만, CLI는 그런 장치가 없다.

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. `democue --help`, `democue <명령> --help` 텍스트 | 표준 관례, 추가 기능 없음 | 응답 JSON 구조는 텍스트로만 설명됨 |
| B. A + `democue schema <명령>`이 인자·응답 JSON Schema 출력 | 에이전트가 응답 구조를 정확히 앎, 8장 스키마 파일을 그대로 재사용 | 명령 하나 추가 |
| C. 에이전트용 안내 문서(예: 저장소의 사용 안내 파일)를 따로 둠 | 사용 흐름(8.11절)과 예시까지 전달 가능 | 코드와 문서가 어긋날 위험 |

결정 시점: 6단계 전.

### D-26 평가 도구 구현 방식

10장의 합성 데이터 생성(오디오 밀기·구간 셔플·TTS 변형)과 지표 계산(검출률, 오탐률, ROC)을 무엇으로 만들지. 제품 코드에서 Python을 뺐으므로 평가 도구도 정해야 한다.

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. C++ `democue dev synth` / `dev eval` 명령 | 언어 하나, 제품과 같은 정규화·로그 파서 재사용 | 오디오 편집·그래프 출력 구현 부담, 실험 속도 느림 |
| B. 합성은 FFmpeg 명령줄 + 셸 스크립트, 지표 계산만 C++ `dev eval` | 오디오 밀기·자르기는 FFmpeg가 이미 잘함, 지표 로직은 제품 코드와 공유 | FFmpeg 명령줄 도구 설치 필요, 셸 스크립트의 OS 차이 |
| C. 평가 도구만 별도 스크립트 언어(제품과 분리된 `eval/`) | 실험·그래프가 빠름 | 제품과 다른 언어로 로그 파싱·정규화를 다시 구현, "Python 없음" 방향과 어긋남 |

- TTS 변형(E3)은 D-3 TTS 엔진에 따라 생성 방법이 달라진다.
- 결정 시점: 5단계 전(합성 데이터가 처음 필요한 단계).

### D-27 오프라인 분석의 대본 입력 형식

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. 텍스트만, 한 줄에 내레이션 한 문장 | 준비 쉬움 | 의도 시각이 없어 `delay_ms`를 못 잼(7.2절), 줄 순서와 실제 순서가 다르면 정렬이 틀어짐 |
| B. 줄마다 의도 시작·끝 시각 포함(예: JSONL `{text, start_ms, end_ms}`) | 비교 ①을 실시간 모드와 같은 수준으로 수행 | 시각을 아는 쪽(녹화한 에이전트·편집 도구)이 만들어 줘야 함 |
| C. 실시간 모드로 녹화한 세션의 `intents.jsonl`을 그대로 입력 | 추가 작업 없음, 녹화 당시 의도 시각 그대로 | DemoCue 실시간 모드로 녹화한 영상에만 쓸 수 있음 |
| D. A~C를 모두 받음(형식 자동 판별) | 유연 | 입력 형식 검증·테스트 증가 |

결정 시점: 5단계 전.

### D-28 별도 TTS 오디오 입력 형식

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. 영상 전체 길이의 TTS 오디오 파일 하나 + 오프셋 | 구현 단순(`FileAudioSource` 그대로) | TTS를 문장별 클립으로 관리하는 경우 사용자가 미리 합쳐야 함 |
| B. 문장별 클립 여러 개 + 각 클립의 영상 기준 시작 시각 목록 | TTS 도구 산출물을 그대로 사용, 클립 시작 시각이 곧 의도 시각이 되어 비교 ①의 지연까지 계산 가능 | 목록 형식 정의 필요, 클립을 이어 붙이는 입력 구현 추가 |
| C. 오디오 트랙이 여러 개인 영상 파일에서 트랙 번호 지정 | 편집 도구에서 트랙을 분리해 내보낸 파일을 바로 사용 | 컨테이너 형식별 트랙 처리 필요(D-14와 연관) |

결정 시점: 5단계 전.

### D-29 `democue analyze` 실행 방식과 처리 속도 목표

| 선택지 | 장점 | 단점 |
|--------|------|------|
| A. 동기 실행: 끝날 때까지 기다렸다가 리포트 출력 | 단순, 데몬 불필요 | 긴 영상은 에이전트 셸 타임아웃(R-9)을 넘을 수 있음 |
| B. 백그라운드 실행: 데몬으로 처리하고 즉시 `session_id` 반환, `democue report`로 진행률·결과 조회 | 타임아웃 문제 없음, 실시간 모드의 데몬·소켓 재사용 | 진행 상태 응답 형식 추가, 데몬 수명 관리(D-23 남은 항목)와 얽힘 |
| C. 둘 다(`--wait` 옵션) | 짧은 영상은 A, 긴 영상은 B | 두 경로 테스트 |

- 처리 속도 목표(예: 영상 길이 대비 처리 시간)는 요구사항에 없다. 대상 하드웨어(D-4)와 Whisper 모델(D-5) 결정 후 5단계 측정값을 보고 정한다.
- 결정 시점: 5단계 전.

### 결정 필요 사항 요약

| ID | 항목 | 필요 시점 |
|----|------|-----------|
| D-1 | 대상 OS | 2단계(개발 OS), 7단계(대상 OS) |
| D-2 | 화면 캡처 방식 | 7단계 |
| D-3 | TTS 엔진과 오디오 경로 | 4단계 / 7단계 |
| D-4 | 패키지 관리 도구, 대상 하드웨어·GPU | 1단계 / 3단계 |
| D-5 | Whisper 모델 크기 | 4단계 |
| D-6 | 대본 활용 방식 | 4단계 |
| D-7 | 확정: 숫자는 직접 만든 규칙, 내용어는 Kiwi | - |
| D-8 | 1차 점수 방식, 임계값, 전체 정렬 방식 | 5단계 |
| D-9 | 메모리 보관 시간 | 6단계 |
| D-10 | 정합성 규칙 정의 방식 | 5단계 |
| D-11 | OcrWorker 개수 | 3단계 |
| D-12 | OCR 모델 버전 | 1단계 |
| D-13 | VAD 방식 | 4단계 |
| D-14 | 미디어 디코딩 | 2단계 |
| D-15 | 영상 안 자막 존재 | 2단계 |
| D-16 | 비교 대상 아님 판정 | 5단계 |
| D-17 | 저장소 RAG 구성 | 8단계 |
| D-18 | 평가 데이터 규모·목표 수치 | 5단계 |
| D-19 | (삭제됨) | - |
| D-20 | OCR 검증 통과 기준 | 1단계 시작 전 |
| D-21 | 글자 없는 화면 처리 | 7단계 이후 |
| D-22 | 지표 CLI 노출 | 6단계 |
| D-23 | 확정: 데몬 + 로컬 소켓. 남은 항목(데몬 띄우기, 소켓 위치, 동시 세션) | 6단계 |
| D-24 | 확정: Python 없음, 전부 C++ | - |
| D-25 | 명령 사용법 안내 방식 | 6단계 |
| D-26 | 평가 도구 구현 방식 | 5단계 |
| D-27 | 오프라인 분석 대본 입력 형식 | 5단계 |
| D-28 | 별도 TTS 오디오 입력 형식 | 5단계 |
| D-29 | `analyze` 실행 방식, 처리 속도 목표 | 5단계 |
