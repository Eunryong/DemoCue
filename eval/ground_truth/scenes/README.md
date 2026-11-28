# 장면 전환 정답 라벨 형식

2단계 장면 전환 검출(design.md 10.5)의 정답이다. 영상은 `eval/datasets/`에 있고 커밋하지 않는다. `build.sh`가 라벨을 만들고, P1 입력 영상도 함께 만든다.

## 파일

| 파일 | 영상 | 전환 |
|------|------|------|
| `car.json`, `work.json`, `food.json` | `eval/datasets/synthetic/<이름>/<이름>.mp4` (1920×1080, 30 fps, 약 61초) | 영상마다 크로스페이드 9개 |
| `p1.json` | `eval/datasets/p1/p1.mp4` (1920×1080, 30 fps, 600초) | 크로스페이드 54개, 이어 붙인 경계의 컷 7개, 라벨 없는 구간 2개 |

## 형식

```json
{
  "transitions": [
    {"kind": "gradual", "start_ms": 6339, "end_ms": 6839},
    {"kind": "cut", "start_ms": 60600, "end_ms": 60600}
  ],
  "unlabeled": [
    {"start_ms": 184266, "end_ms": 337033}
  ]
}
```

- 시각은 영상 첫 프레임을 0으로 하는 밀리초다.
- `gradual`: 크로스페이드. 앞 장면이 사라지기 시작한 때부터 다 사라진 때까지다. 합성 영상의 `timeline.json`에서 이웃한 두 장면이 겹치는 0.5초 구간이다.
- `cut`: 한 프레임 사이의 전환. `start_ms`와 `end_ms`가 같다.
- `unlabeled`: 정답이 없는 구간. 이 안에서 정답과 맞지 않은 검출은 오검출로 세지 않고 따로 센다.

## 채점

`democued dev bench --log-dir <dir> --labels <json>`이 채점한다.

- 검출 하나가 `[start_ms − 100, end_ms + 100]` 안에 있으면 그 전환을 맞춘 것이다. 100 ms는 design.md 10.5의 ±3프레임이다.
- 전환 하나에는 검출 하나만 맞는다. 같은 전환 안의 두 번째 검출은 오검출이다.
- 장면 0의 시작(`transition: start`)은 검출로 세지 않는다.

## P1 영상

`build.sh <synthetic_dir> <nunti.mp4>`로 만든다. 순서는 car, work, food, NUNTI, car, work, food, NUNTI(앞 78.7초)이고 18,000프레임에서 자른다.

- NUNTI 녹화(`nunti_demo_2026-11-15_v3.mp4`, 2560×1440, 24 fps, 152.75초)는 lanczos로 1920×1080, 30 fps로 바꾼다.
- 합성 영상 세 개에는 `timeline.json`의 전환을 각 구간 시작 시각만큼 밀어 적는다.
- NUNTI 구간은 정답을 만들지 않아 `unlabeled`로 둔다.
- 구간 경계 7곳은 컷이다.
