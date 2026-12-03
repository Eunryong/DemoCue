# 6단계 상주 데몬과 에이전트 CLI: D-9, D-23 남은 항목

작성일: 2026-11-30. 판정: **명령 8개(design.md 8장의 7개 + `analyze`) 모두 JSON Schema 검증 테스트 통과, 종료 코드 0/1/2와 에러 코드 9개 모두 테스트, `wait-change` 대기 중 `observe` 응답 테스트 통과. P4 통과(2026-12-04, 30분 측정, 외부 측정 p95 11.7 ms, 아래).**

## 요약

- 에이전트는 `democue <명령>`을 실행하고 표준 출력의 JSON 한 줄을 읽는다. `democue`는 인자를 검사하고 로컬 소켓으로 상주 데몬 `democued`에 요청 한 줄을 보내 응답 한 줄을 그대로 출력한다. 엔진, OpenCV, 모델은 `democued`만 링크한다(R-14, D-23). CMake가 `democue`의 링크 목록에 엔진·OpenCV·ONNX Runtime·whisper가 들어가면 구성 단계에서 실패한다.
- `democue start`가 `democued`를 띄운다. 데몬 프로세스 하나가 세션 하나를 맡고 `stop`과 함께 끝난다. 두 번째 `start`는 `SESSION_ALREADY_RUNNING`이다.
- 처리 스레드(T2, T3, T5)가 넣은 이벤트는 새 스레드 T7이 디스크 로그(JSONL)에 쓰고, 같은 묶음을 메모리 `StateStore`에 적용한다. 디스크와 메모리가 같은 순서로 같은 이벤트를 받으므로 둘이 어긋나지 않는다. 대기 명령은 `StateStore`의 버전 번호와 조건 변수로 깨어난다(design.md 4.5의 EventBus).
- `democue report`는 데몬에 묻지 않고 세션 로그 디렉터리를 읽어 CLI 프로세스 안에서 만든다. 세션 중이든 끝난 뒤든 경로가 하나다. `democue analyze`는 소켓 쌍으로 연결한 일회용 `democued`가 처리한다.
- 실제 모델로 에이전트 흐름 전체를 돌려 봤다(아래 "실제 모델로 한 번"). `start` → `wait-change` → `observe` → `wait-speech-end` → `check`(final, `cause=none`) → `report`(partial) → `stop` → `report`(데몬 없이) 순서가 모두 `ok=true`였다. 이 실행에서 `wait-speech-end`가 연속 내레이션에서 끝나지 않는 버그를 찾아 고쳤다.

## 소유자 결정 (이번 단계 전에 받음)

| 결정 | 내용 | 구현 |
|------|------|------|
| D-23 데몬 띄우기 | A. `democue start`가 `democued`를 백그라운드로 띄운다. 고아 정리, 남은 소켓 처리 포함 | 아래 "프로세스와 소켓" |
| D-23 소켓 위치 | A. 사용자 런타임 디렉터리의 고정 경로, 소유자 전용 권한 | `$XDG_RUNTIME_DIR/democue/`, 없으면 `$TMPDIR/democue/`(macOS에서 사용자별). 디렉터리 0700, 소켓 0600. 소유자가 다르거나 심볼릭 링크면 거부한다 |
| D-23 동시 세션 | 한 번에 하나. 두 번째 `start`는 정해진 에러 | `SESSION_ALREADY_RUNNING`, `details.session_id`에 실행 중인 세션 |
| D-23 Windows | 범위 밖(D-1 macOS 우선) | |
| D-9 `retention_s` | 600 s 메모리. 더 오래된 구간은 design.md 8장대로 | `observe --at`과 `check`는 `RANGE_EVICTED`, `report`는 디스크에서 읽는다 |
| 의존성 | json-schema-validator 승인(6단계) | vcpkg `json-schema-validator`, builtin-baseline으로 2.4.0 고정. 테스트에서만 쓴다. 다른 새 의존성 없음 |
| 실시간 입력 | 실시간 캡처는 7단계. 6단계 데몬의 실시간 입력은 기존 파일 입력을 속도 1로 재생 | `--video-kind file`, `--audio-kind file|from_video`만 받는다. `live`, `loopback`은 `INVALID_ARGUMENT`이고 `details.supported`에 받는 값을 적는다(잠정, 아래). 에이전트 쪽 명령은 실시간 캡처가 와도 그대로다 |
| 기존 결정 | D-4 OCR CPU·whisper Metal, D-27 A, D-28 A, D-29 A, count_mismatch 기본 꺼짐, 오프라인은 기다리고 실시간은 T2·T4에서 기다리지 않음 | 바꾸지 않았다. `analyze`는 동기 실행이다 |

## 구성

| 모듈 | 하는 일 |
|------|---------|
| `src/protocol/` (`democue_protocol`, std + nlohmann + POSIX) | 에러 코드 9개와 `retryable` 표, 응답 봉투와 `exit_code`(종료 코드를 정하는 유일한 곳), `<time>` 해석과 `WallClock`, 소켓 줄 송수신, 런타임 디렉터리, 데몬 세션 기록과 로그 루트의 세션 목록(둘 다 `sessions.jsonl`), 명령 8개의 인자 표 `kCommands`와 검증 함수 `parse_request`. CLI와 데몬이 같은 표와 같은 검증 함수를 쓴다 |
| `src/shared/` (`democue_shared`, 헤더만, std만) | 로그·응답·플래그에 쓰는 enum과 문자열 이름 표 하나씩(`WireNames`), `wire_name`과 `parse_wire`. 쓰는 쪽과 읽는 쪽이 같은 표를 쓴다. 여러 모듈이 쓰는 상수(백분위, 단위, UTF-8) |
| `src/cli/` (`democue`) | 인자 검증(틀리면 종료 코드 2, 데몬에 연결하지 않음), 명령별 경로: 데몬에 묻기, `start`의 소켓 활성화, `report`는 로컬, `analyze`는 일회용 데몬 |
| `src/engine/` | `Engine` 파사드(5.10): 파일 입력, 큐, 처리 스레드, 세션 로그, `StateStore`. T7 저널 스레드. 발화 시작·끝 이벤트(T5), 움직임 값(T2의 원자 변수) |
| `src/compare/` | 순수 함수 추가: 시각이 있는 의도를 비교 단위로(`TimedIntents`), `check_status`, `view_screen`(읽기 순서, 줄 번호, 자막 역할, 정합성), `find_text`(contains/exact/regex/fuzzy), `top_text` |
| `democue_report` | 진행 중인 로그도 읽는 `read_session_dir`, `check_data`(8.5 비교 결과 모양), `report_reply`(필터, 커서, `pipeline_gap`), `finding_json` |
| `src/daemon/` (`democued_server`, `democued`) | `Daemon` 상태 기계 `Idle | Starting | Running | Stopped`, 연결마다 스레드 하나, 명령 처리기(start, stop, observe, check, wait-change, wait-speech-end), 일회용 analyze, `dev p4` |
| `schemas/` | `defs.json`, `envelope.json`, 명령마다 `<명령>.json`(draft-07 표기, `$defs` 참조). 모든 필드를 `required`로, `additionalProperties: false`로 둬서 스키마에 없는 필드가 나오면 테스트가 깨진다 |

## 프로세스와 소켓

런타임 디렉터리에 네 파일이 있다: `democued.sock`, `democued.lock`, `sessions.jsonl`(데몬이 띄운 세션. 응답 없는 데몬이 죽은 것인지 끝난 것인지 가르는 데만 쓴다), `democued.log`(데몬의 표준 에러). 세션 목록은 로그 루트(`--out`, 기본 `./sessions`)의 `sessions.jsonl`에도 남는다. `report`는 이 목록을 읽으므로 재부팅으로 런타임 디렉터리가 지워져도 세션을 찾는다.

**`democue start` 순서.**

1. 인자를 검증한다. 틀리면 종료 코드 2이고 아무것도 띄우지 않는다.
2. 소켓에 연결해 본다. 되면 그 데몬에 `start`를 보낸다(세션이 돌고 있으면 `SESSION_ALREADY_RUNNING`).
3. 연결이 안 되면 잠금 파일에 `flock(LOCK_EX|LOCK_NB)`를 건다. 잡히면 살아 있는 데몬이 없다는 뜻이므로 남은 소켓 파일을 지우고, CLI가 직접 bind·listen한 뒤 `democued serve --listen-fd 3 --lock-fd 4`를 `POSIX_SPAWN_SETSID`로 띄운다. 듣는 소켓과 잠금을 넘겨받으므로 데몬이 뜨기 전에 보낸 연결도 대기열에 남는다. 연결을 위해 폴링하지 않고, bind 경쟁도 없다. 잠금이 다른 프로세스에 잡혀 있으면 5 ms마다 최대 1 s 다시 연결해 본다.
4. 데몬은 모델을 읽고 `Engine`을 만들고 `session.json`을 쓰고 세션 기록을 남긴 뒤, 첫 프레임이 처리되어 장면 0이 생기면 응답한다(8.2).

잠금은 데몬이 살아 있는 동안 쥐고 있고, 프로세스가 어떻게 죽든 커널이 푼다. 그래서 "잠금이 풀려 있으면 데몬이 없다"가 항상 맞고, 남은 소켓 파일을 판단하는 데 다른 표시가 필요 없다.

| 상황 | 판단 | 결과 |
|------|------|------|
| 세션 없이 조회 | 연결 실패, 기록 없음 또는 마지막 세션에 `summary.json` 있음 | `SESSION_NOT_STARTED` |
| 데몬이 죽음 | 연결 실패, 마지막 세션에 `summary.json` 없음 | `ENGINE_UNREACHABLE`(재시도 가능), `details`에 session_id, log_dir. 다음 `start`는 잠금이 풀려 있어 된다 |
| 데몬이 멈춤 | 연결은 되는데 명령별 기한 안에 응답 없음 | `ENGINE_UNREACHABLE`, 잠금 파일의 pid를 `details.pid`에 |
| `start` 뒤 아무 요청 없음 | 띄운 뒤 `start`가 오지 않음(CLI가 그 사이 죽음) | 데몬은 그대로 떠 있고, 다음 `start`가 이 데몬에 붙는다 |
| 잊힌 세션 | 입력 파일이 끝났고 요청이 없음 | 세션은 `stop`이나 신호가 올 때까지 그대로다. 다음 `start`는 `SESSION_ALREADY_RUNNING`과 세션 id를 받는다 |
| SIGTERM, SIGINT | | `stop`과 같다 |
| 처리 스레드 예외 | `StateStore`가 에러와 함께 닫힘 | 조회는 `ENGINE_ERROR`. `stop`은 세션을 끝낸다. `speed=max`에서 T2나 T5가 끝나면 프레임 큐를 닫고 오디오 링의 읽기를 멈춰, T1과 T4가 자리를 기다리지 않고 버린다 |
| 요청 처리 중 예외 | 연결 스레드가 잡음 | `ENGINE_ERROR` 응답, `democued.log`에 `request_failed`. `start`에서 났으면 실패한 `start`처럼 데몬이 끝난다 |

**`stop`.** 입력을 멈추고 큐를 닫아 T2, T3, T5가 남은 일을 마치게 한 뒤 `summary.json`을 쓴다. drain 기한을 넘기면 `report_ready=false`로 먼저 답하고, 스레드를 기다린 뒤 요약을 쓰고 끝난다. 응답을 쓰기 전에 소켓을 지우므로 바로 다음 `start`가 끝나 가는 데몬에 붙지 않는다.

`stop`이 시작되면 accept 루프는 drain이 끝나기 전에 끝나고 데몬 종료 단계(`finish`)에서 엔진을 한 번 더 멈춘다. SIGTERM이 `stop` 중에 와도 같다. `Engine::stop`은 호출을 하나씩 돌리므로 뒤에 온 쪽은 앞의 호출이 끝나기를 기다렸다가 같은 요약을 받거나 같은 에러를 다시 던진다. 요약은 한 번만 쓴다.

`Starting` 중의 `stop`(에이전트 셸 타임아웃이 느린 `start`를 죽인 뒤, R-9)은 시작을 취소하고 바로 `SESSION_NOT_STARTED`로 답한다(잠정). `details.session_id`에 취소한 세션이 있다. 시작을 기다리지 않는 이유는 `start`가 최대 120 s 걸릴 수 있는데 `stop`의 CLI는 drain + 10 s만 기다리기 때문이다. 시작이 끝나면 그 `start`는 `ENGINE_UNREACHABLE`로 답하고, 데몬은 만들어진 세션을 멈춰 `summary.json`을 쓴 뒤 끝난다.

`stop`이 로그를 닫은 뒤 도착한 `check`는 의도를 기록할 수 없으므로 `SESSION_NOT_STARTED`("the session is stopping")로 답하고 아무것도 남기지 않는다. 의도 큐(4,096)가 가득 찼을 때도 같은 코드로 답하며, 메시지는 두 경우를 함께 적는다(세션이 도는 중에 "stopping"이라고만 말하지 않도록).

**`analyze`.** CLI가 `socketpair`를 만들고 `democued serve --conn-fd 3`을 띄워 요청 하나를 보내고, 기한 없이 응답을 기다린다(D-29 A). 잠금을 쓰지 않으므로 실시간 세션과 겹쳐도 서로 막지 않는다. 일회용 데몬은 `analyze`만 받는다. 상주 데몬에 `analyze`를 보내면 `INVALID_ARGUMENT`다. 결과는 `--out`의 세션 목록에 `a-` id로 남아 `democue report --session a-... --out <같은 곳>`으로 다시 볼 수 있다.

**`democued`와 모델 찾기.** `democued`는 실행 중인 `democue`와 같은 디렉터리에 있어야 한다. 모든 실행 파일을 `build/<preset>/bin`에 모았다. 모델 디렉터리는 `start`·`analyze`의 `--model-dir`, 없으면 `$DEMOCUE_MODEL_DIR`(CLI가 띄운 데몬에 환경이 그대로 간다), 설치된 `democued` 옆 `../share/democue/models`, 빌드 때 기록한 `<소스>/models` 순서로 정한다. 파일 이름 네 개(det PP-OCRv4, korean rec v5와 사전, whisper large-v3-turbo-q5_0)는 테스트가 `scripts/models.txt`와 맞는지 확인한다.

## 명령별 동작 (design.md 8장이 열어 둔 것)

**시각.** `t_ms`는 미디어 시각이다. `wall = 시작 벽시계 + t_ms / speed`이고, 이 변환은 `WallClock` 한곳에 있다. 지금 시각은 세션 시계에서 구한다(`StateStore`의 `media_now_ms`는 이벤트가 올 때만 움직인다).

**`check`.**

- 의도의 정체성은 (정규화한 텍스트, 시작 시각)이다. 같은 의도로 다시 부르면 같은 `intent_id`를 받고, 새로 준 `--end`나 `--hint`는 갱신한다. `check_id`는 부를 때마다 하나씩 는다. 새 의도나 바뀐 의도만 `intents.jsonl`에 한 줄씩 쓴다. 그래서 `pending`을 여러 번 물어도 리포트 단위가 늘지 않는다.
- 판정은 오프라인과 같은 `analyze()`다. 이 의도와 창이 겹치는 의도들을 `TimedIntents`로 넘긴다. 비교 ①은 `align_intent`(창 `[s − 2 s, e + 5 s]`, 끝이 없으면 지금), 비교 ②는 정렬된 구간의 단어로 5단계와 같은 단어별 창을 쓴다. IDF는 메모리에 남은 장면들로 계산한다.
- `status`: `no_speech`는 창이 닫혔는데(`지금 ≥ e + 5 s`) 창 안에 final이 없을 때. `pending`은 `--end`가 없거나, 창이 열려 있는 동안 말하는 중이거나, 창이 열려 있는데 빠진 단어가 있거나, 들린 구간이 끝난 지 1 s가 안 됐거나, 비교 ② 창의 장면 OCR이 아직 안 왔을 때. 그 밖은 `final`. 그래서 `wait-speech-end` 뒤의 `check`는 5 s를 기다리지 않고 바로 `final`이 될 수 있다.
- `retry_after_ms`는 `pending` 이유가 바뀔 수 있는 가장 이른 시각이다(창 닫힘, 들린 끝 + 1 s, 말하는 중 500 ms, OCR 대기 250 ms). 벽시계 ms로 준다.
- `--wait-final-ms`는 저장소가 바뀌거나 `retry_after_ms`가 되면 판정을 다시 하고, `final`이 되거나 기한이 되면 그때 상태로 답한다.
- `RANGE_EVICTED`는 `max(0, start − 2 s)`가 메모리 보관 시작보다 앞설 때. 미래 `start`는 받고 `pending`이다.

**`wait-change`.** 현재 장면으로, 부른 순간에 먼저 평가한다(이미 참이면 `elapsed_ms = 0`).

| 조건 | 참이 되는 때 |
|------|-------------|
| `--text-appears` | 현재 장면 OCR이 준비됐고 `find_text`가 UI 블록을 찾음. contains·exact는 정규화 문자열, regex는 OCR 원문에 ECMAScript, fuzzy는 비교 ②와 같은 자모 부분 문자열 유사도. `--region`은 블록 중심이 상자 안 |
| `--text-disappears` | 현재 장면 OCR이 준비됐고 fuzzy 0.85로 찾지 못함. OCR 대기·버림 중에는 참이 되지 않는다 |
| `--scene-change` | 현재 `scene_id`가 `--after-scene`(기본: 부른 순간의 장면)보다 큼 |
| `--region-change` | 부른 뒤 새 장면이 시작됨(잠정. 아래 "design.md와 다른 것") |
| `--stable` | 안정 판정 시각 − 300 ms부터 `--for-ms`가 지났고, `--no-require-ocr`가 아니면 OCR도 준비됨. 그 시각에 깨어난다 |

**`wait-speech-end`.** 부른 순간에 열려 있던 발화(말하는 중이거나 final이 아직 없는 발화)만 기다린다. 기본은 그 발화의 final, `--no-require-final`은 그 발화의 VAD 끝이다. 부른 순간에 열린 발화가 없으면 바로 `ended=true, was_speaking=false`.

**`observe`.** `text_blocks`는 읽기 순서, `line_index`는 세로 중심이 작은 블록 높이의 절반 안이면 같은 줄, `role`은 5단계 자막 규칙(D-15). `motion_level`은 T2가 프레임마다 쓰는 원자 변수다. `change_regions`는 항상 빈 배열이다. `--at`이 미래면 `RANGE_IN_FUTURE`(`details.retry_after_ms`), 보관 구간 앞이면 `RANGE_EVICTED`.

**`report`.** 단위는 의도(`intents.jsonl`)가 있으면 의도, 없으면 `start --script-file`로 준 `script.txt`의 줄, 없으면 들은 문장이다. 판정을 다시 계산하므로 리포트 판정이 `check`가 그때 답한 것과 다를 수 있다(뒤에 들어온 final, 더 많은 장면의 IDF). 리포트 쪽이 기준이다. `summary.json`이 없으면 `partial=true`. 장면 OCR을 버린 곳은 `pipeline_gap` 항목이다. 커서는 `"o:<offset>"`이다.

## 실제 모델로 한 번

2026-11-30, release 빌드, `eval/datasets/synthetic/car/car.mp4`(`from_video`), 실제 모델. 배터리 전원이라 아래 시간 값은 참고용이다.

| 명령 | 결과 |
|------|------|
| `start` | `ok=true`, 1920×1080 30 fps, `warmup_ms` 3442 |
| `wait-change --stable` | 520 ms 뒤 `satisfied=true` |
| `observe` | 장면 0, OCR 준비, 블록 "길벗", "포롱과 함께 달리는 주행 동반자" 등 |
| `wait-speech-end` | 고치기 전: 20 s 뒤 `ended=false`. 고친 뒤: 열린 발화의 final에서 끝남(4.8 s) |
| `check` (2번 문장, `--start s:6339 --end s:13057`) | `final`, `cause=none`, coverage 1.0, `delay_ms` −69, 비교 ② 점수 0.98 |
| `report` (세션 중) | `partial=true`, `checks_total` 1 |
| `stop` | 프레임 765개 모두 처리, 버림 0, `counts.checks` 1 |
| `report` (데몬 없이) | `partial=false`, 같은 세션 |
| `observe` (stop 뒤) | `SESSION_NOT_STARTED`, 종료 코드 1 |

`analyze`(e0tts_car, 별도 TTS, 대본): `dropped_total = 0`, 1818/1818 프레임, final 10개, `content_sync` 문제 2개. `democue report --session a-...`가 같은 항목을 냈고 `democued dev analyze`도 같은 2개를 냈다.

## P4: 조회 명령 응답

측정 도구: `democued dev p4 --video <30분 영상> --audio-kind from_video --minutes 30 --out <dir>`. 실제 `democue start`를 외부 프로세스로 실행한 뒤 1초마다 `democue observe`를 `posix_spawn`하고, 시작부터 `waitpid`까지를 `steady_clock`으로 잰다. 표준 출력의 `meta.elapsed_ms`도 같이 적는다(`p4.jsonl`). 끝나면 `democue stop` 뒤 p50/p95/max, 실패 수, 하드웨어를 출력한다. 30분 입력은 합성 car·work·food 영상(각 60.6 s, 1080p30, 내레이션 포함)을 ffmpeg concat으로 10번 이어 붙인 1842.7 s 파일이다(`eval/datasets/p4/`, 커밋하지 않음). OCR과 whisper가 실제로 도는 부하다.

**30분 측정 (2026-12-04): 통과.** AC 전원, 덮개 열림, `caffeinate -dimsu`로 한 번만 돌렸다. 측정 동안 `pmset -g log`에 잠자기와 깨어남이 없다. Apple M5 Pro, 18코어, 48 GiB, macOS 26.7.1. 시작할 때 부하 평균은 4.1이었다.

| | p50 | p95 | max | 횟수 |
|---|---|---|---|---|
| 외부 측정 (프로세스 시작~`waitpid`) | 7.84 ms | **11.69 ms** | 17.03 ms | 1800 |
| `meta.elapsed_ms` | 1 ms | 3 ms | 6 ms | 1800 |

- 실패 0, `start` 2004 ms, `stop` 종료 코드 0.
- 기준(외부 측정 p95 ≤ 50 ms)의 약 4분의 1이다. 외부 시간의 대부분은 `democue` 프로세스 생성과 동적 로딩이고, 데몬 안 처리(`meta.elapsed_ms`)는 몇 ms다.
- 부하가 실제로 돌았다: 세션 1799 s 동안 프레임 53973개를 모두 처리했고(버림 0), OCR한 장면 293개, final 발화 293개다. OCR 큐와 오디오도 버린 것이 없다. 메모리 보관 600 s를 세 번 넘긴 뒤에도 느려지지 않았다(가장 느린 세 번은 1400·736·423번째).
- 결과 파일은 `eval/datasets/p4/run-2026-12-04/`(`p4.jsonl`, `summary.txt`, `env.txt`, 세션 로그)에 있고 커밋하지 않는다. 입력 `eval/datasets/p4/p4_30min.mp4`는 `list.txt`로 ffmpeg concat해 다시 만든다.

다시 재는 방법: AC 전원, 덮개 열림, `pmset -g log`에 잠자기 없음, 부하가 낮을 때 `caffeinate -dimsu build/release/bin/democued dev p4 --video eval/datasets/p4/p4_30min.mp4 --audio-kind from_video --minutes 30 --out <dir>`를 한 번에 하나만 돌린다.

## 테스트

- 스키마: 출력하는 테스트는 모두 `valid_envelope`로 검사한다(한 줄인지, 봉투 스키마, 명령의 `data` 스키마). `ok` 응답의 명령에 스키마 파일이 없으면 실패한다. 표와 스키마가 따로 적힌 목록(에러 이름, 명령 이름, 명령별 스키마 파일)은 테스트가 서로 맞는지 확인한다.
- 종료 코드와 에러 코드: 0, 1, 2와 9개 코드 모두 실제 `democue` 실행 파일 또는 처리기 테스트에서 나온다. `SESSION_NOT_STARTED`, `SESSION_ALREADY_RUNNING`, `ENGINE_UNREACHABLE`(kill −9 뒤, 응답 없는 데몬), `INVALID_ARGUMENT`(표 규칙마다, 데몬이 판단하는 `end < start`), `SOURCE_UNAVAILABLE`, `MODEL_LOAD_FAILED`, `ENGINE_ERROR`는 끝에서 끝까지, `RANGE_EVICTED`, `RANGE_IN_FUTURE`는 처리기 테스트다.
- `wait-change` 대기 중 `observe`: 프로세스 안 서버 테스트에서 `wait-change --text-appears 도착`이 저장소에서 기다리는 것을 확인한 뒤(`waiters() == 1`) 다른 연결의 `observe`가 답하는 것을 보고, 그다음 OCR을 풀어 "도착했어요"가 나오면 `satisfied=true`가 된다. 실제 `democue` 프로세스로도 같은 흐름을 돈다.
- 모델 없는 가짜 데몬(`build/<preset>/fake-bin/democued`)이 끝에서 끝까지 테스트를 맡는다. 가짜는 OCR 추론과 ASR 추론뿐이다(CONTRIBUTING.md 5).
- 커밋마다 debug·release 빌드 경고 0, `ctest -j 18` 통과를 따로 확인했다(커밋을 하나씩 체크아웃해 빌드하고 테스트하는 스크립트로). 결과는 PR 설명에 커밋별로 적는다.
- 독립 검증(FAIL) 뒤 고친 것마다 먼저 실패하는 테스트가 있다. `stop` 중 SIGTERM(고치기 전 3번 중 3번 `thread::join failed: Invalid argument`), `stop` drain 중 루프 종료, 실패한 T5와 막힌 T4(고치기 전 20 s 넘게 멈춤), 닫힌 프레임 큐의 막힌 push(같음), `Starting` 중 `stop`, 로그가 닫힌 뒤 `check`, 요청에서 빠져나온 예외(고치기 전 `std::terminate`, 종료 코드 134).

## design.md와 다른 것

design.md 본문은 이 PR에서 고치지 않았다. 고쳐야 할 곳을 적는다.

| 곳 | design.md | 구현 | 이유 |
|----|-----------|------|------|
| 4.1 T7, 5.7, 5.8 | `StateStore`가 `SessionLog`에 쓰고 EventBus가 따로 있다 | 처리 스레드는 `SessionLog` 큐에 넣고, T7이 파일과 `StateStore`에 같은 묶음을 쓴다. EventBus는 `StateStore`의 버전 번호와 조건 변수다 | T2는 실시간에서 락을 기다리면 안 된다(CONTRIBUTING.md 4). 저장소가 하나뿐이면 디스크와 메모리가 어긋날 수 없다 |
| 9.6 대기 해제 | 클라이언트가 끊기면 그 대기 구독만 해제 | 대기는 기한(최대 60 s)까지 남고, 응답을 쓰다 실패하면 `client_gone`을 남긴다 | 연결마다 스레드이고 대기는 어디에도 등록하지 않으므로 해제할 구독이 없다. 세션은 영향을 받지 않는다 |
| 4.1 T8 | 요청 처리 스레드 1개 | accept 스레드 1개 + 연결마다 스레드 1개 | 대기 명령은 최대 60 s이고 동시에 몇 개뿐이다. 이벤트 루프와 기한 힙보다 코드가 훨씬 작다. 기다리는 스레드는 어디에도 등록하지 않으므로 CLI가 죽어도 치울 것이 없다 |
| 8.1 세션 연결, 9.6 | 연결 단위·위치는 D-23 | 데몬 하나 = 세션 하나, 소켓 활성화 | 위 "프로세스와 소켓" |
| 8.4 `change_regions` | 장면 안 변화 영역 | 항상 `[]` | 엔진에 변화 영역 검출이 없다(ocr-queue-p2.md에서 미룸) |
| 8.6 `--region-change` | 영역 안 변화 면적이 비율 이상 | 부른 뒤 새 장면이 시작되면 참, `matched`는 null, `--min-area-ratio`는 쓰지 않음 | 엔진이 알 수 있는 변화는 장면 전환뿐이다. 장면 안 국소 변화는 시간 초과가 된다. 잠정 |
| 8.7 `wait-speech-end` | "현재 발화가 끝날 때까지" | 부른 순간에 열려 있던 발화 하나만 | 연속 내레이션에서 "말이 없고 모든 발화가 final"은 거의 오지 않는다(실제 모델 실행에서 확인) |
| 8.5 `cause` | `tts(timing)` 행 | 없음. `fidelity_ok`는 coverage와 치환만 본다. `delay_ms`는 응답에 있다 | D-8이 `T_delay`를 정하지 않았다. 잠정 |
| 8.5 `--hint screen` | 비교 대상 힌트 | `auto`와 같다 | 자동 제외 규칙이 7.5 #2, #3뿐이라 `screen`이 바꿀 것이 없다. 잠정 |
| 8.2 `--profile` | 설정 묶음 | `default`만 받는다 | 설정 파일 읽기가 아직 없다(compare-stage5.md 7.3 행과 같다) |
| 8.2 `--script-file` | 정렬과 어휘 편향 | 로그 디렉터리에 `script.txt`로 복사, 리포트의 두 번째 단위. T5에는 주지 않는다 | D-6 A |
| 9.5 `checks.jsonl` | 비교 결과 기록 | 쓰지 않는다. `intents.jsonl`만 쓰고 리포트가 다시 계산한다 | 판정은 기록된 사실에서 만든다. 결과를 따로 저장하면 두 곳을 맞춰야 한다 |
| 8.10 스키마 표기 | draft 2020-12 | `$schema`는 draft-07, `$defs` 참조는 그대로 | 승인된 검증기(json-schema-validator 2.4.0)가 draft-07을 구현한다. 2020-12 선언도 받고 `$defs` 참조와 `date-time` 형식 검사는 확인했다 |
| 8장 응답 필드 | 대부분 `required` 없음 | 모든 필드 `required`, 실제로 null이 나오는 필드만 nullable(`meta.session_id`·`now_ms`, `check.speech.actual_start` 등) | 필드가 빠지거나 늘면 테스트가 깨져야 한다(CONTRIBUTING.md 4) |
| 8.8 `summary.coverage` | `ocr_scene_ratio`, `asr_gap_ms` | `ocr_skipped_scenes`를 더했다. `asr_gap_ms`는 `partial`일 때 null | 실시간에서 `scene_start` 기록을 버리면 그 장면의 OCR 줄을 붙일 곳이 없다. 5단계는 여기서 실패했다 |
| 8.3 `latency_ms` | 단계별 p50/p95/max | `vision`, `decode_late`, `audio_late` | 지금 히스토그램이 있는 단계만 |
| 8.4 `ocr_status` `failed` | 값 중 하나 | 나오지 않는다 | OCR 예외는 세션을 `ENGINE_ERROR`로 끝낸다 |

## 소유자가 정할 것 (잠정 기본값으로 진행)

1. `live`/`loopback`을 `INVALID_ARGUMENT`(종료 코드 2)로 둘지 `SOURCE_UNAVAILABLE`(종료 코드 1, 재시도 가능으로 적혀 있음)로 둘지. 지금은 `INVALID_ARGUMENT`.
2. ~~데몬 자동 종료 시간~~ 결정됨(2026-11-30): 자동 종료는 없다. 데몬이 꺼지는 것은 요청 유무와 관계없고, `stop`, SIGTERM·SIGINT, 실패한 `start`뿐이다. 떠 있는 데몬의 비용은 모델 메모리뿐이고(입력이 끝나면 처리 스레드는 큐에서 잠든다), 실시간 캡처 세션을 시간으로 끊으면 사용자가 켜 둔 녹화를 데몬이 임의로 끄게 된다.
3. ~~세션 기록 위치~~ 결정됨(2026-11-30): 세션 목록을 로그 루트(`--out`)의 `sessions.jsonl`에 둔다. `report`는 `--out`(기본 `./sessions`)으로 그 목록을 읽는다. 런타임 디렉터리의 기록은 데몬 상태 판단에만 쓴다.
4. ~~모델 디렉터리~~ 결정됨(2026-11-30): 실행할 때 `--model-dir` → `$DEMOCUE_MODEL_DIR` → 설치 경로 `../share/democue/models` → 빌드 때의 소스 `models/` 순서로 찾는다.
5. `T_delay`(D-8) 값과 `tts(timing)` 원인. 그리고 **design.md 8.5의 TTS 오독 예시("급가속"이 "급감속"으로 들림)는 지금 `T_word` 0.8에서 치환으로 잡히지 않는다.** `급가속이`/`급감속이`의 자모 유사도가 약 0.91이다. 4단계에서 ASR 오인식 `급가속이`/`극가속이`를 일치로 보려고 정한 값과 같은 한 자모 차이라 자모 거리로는 둘을 가를 수 없다. 테스트는 잡히는 예(`급제동`)로 썼다.
6. `--hint screen`의 의미.
7. `--region-change`를 새 장면으로 대신하는 것.
8. 프로토콜 버전 필드가 없다. 새로 빌드한 CLI가 예전 데몬과 이야기해도 알아채지 못한다.
9. `Starting` 중의 `stop`과 로그가 닫힌 뒤의 `check`가 `SESSION_NOT_STARTED`로 답한다. design.md 8.3이 `stop`에 허용하는 에러가 이것뿐이라 골랐다.

## 남은 위험과 못 한 것

- 실시간 입력은 파일을 속도 1로 재생한 것이다. 실제 화면·루프백 캡처는 7단계다.
- 장면 안정 판정은 최근 5개 처리 프레임의 움직임 평균이다. 프레임을 버리면(부하가 큰 `ctest -j 18`의 속도 8 재생에서 봤다) 짧은 장면이 안정되기 전에 끝날 수 있다. 테스트 영상은 화면마다 2 s로 늘렸다. 실시간 세션에서 같은 일이 생기는지는 P1 재측정 대상이다.
- CLI가 대기 중에 죽으면 기다리던 데몬 스레드는 기한(최대 60 s)까지 살아 있다가 응답을 못 쓰고 `client_gone`을 로그에 남긴다.
- EOF 없이 끝나는 일회용 analyze 데몬(응답 없이 종료)은 손으로만 확인했다.
- 앞 단계 검증에서 나온 후속 항목 중 이번에 손대지 않은 것: `dev bench` `ocr_latency_from_stable_ms`가 속도 1에서만 유효하다는 경고 없음, `DevBenchTest`의 `cout` rdbuf 복원, R-2 지표가 장면 시작 기준, 오디오만 `dev run`도 `--det/--rec/--dict`를 요구, `요`로 끝나는 명사(주요/필요/중요)에서 들은 문장이 잘림(`src/compare/src/align.cpp`), `no_ocr` 단위의 점수 근거 손실, `--thresholds` 값 범위 검사 없음. 실패한 실행이 예전 `summary.json`/`report.json`을 남기는 문제는 세션마다 새 디렉터리를 만드는 `start`/`analyze`에는 해당하지 않지만 `dev run`/`dev analyze`에는 그대로다.
