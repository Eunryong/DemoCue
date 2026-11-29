# 합성 시연 영상

실제 녹화 대신 OCR 측정용으로 만든 시연 영상 3개의 소스와 정답 라벨이다. 앱, 사람, 수치는 모두 지어낸 것이다. 만든 결과(PNG, aiff, mp4)는 `eval/datasets/synthetic/`에 생기고 커밋하지 않는다.

| 폴더 | 내용 | 길이 |
|------|------|------|
| `car/` | 차량용 주행 동반 앱 "길벗"과 마스코트 "포롱" | 60.6 s, 10컷 |
| `work/` | 팀 협업 웹 서비스 "모락(MORAK)" | 62.4 s, 10컷 |
| `food/` | 음식 픽업 앱 "모락(MORAK)". 왼쪽 슬라이드 글자와 오른쪽 휴대폰 화면 | 61.3 s, 10컷 |
| `asr/` | 비교 ① 검증용 오디오만. 대본(`script`)과 실제로 읽힌 문장(`spoken`)이 다른 문장 10개 | 60.5 s, 10문장 |

- `work`와 `food`는 서로 다른 가상 앱인데 이름이 같다.
- 컷마다 HTML 한 장(`shots/`)을 headless Chrome으로 1920×1080 PNG로 찍고, `say -v Yuna`로 내레이션을 만들고, ffmpeg로 0.5초 크로스페이드를 넣어 30 fps 영상으로 잇는다. 자막과 캡션은 HTML 안에 있다. 다시 만들기: 각 폴더의 `build.sh`.
- `script.md`는 컷별 화면과 내레이션, `timeline.json`은 컷이 보이는 시간이다.
- `labels/syn_<영상>_NN.txt`는 `eval/datasets/synthetic/images/syn_<영상>_NN.png`의 정답이다. 형식은 `eval/ground_truth/ocr/README.md`를 따른다. 해상도는 1920×1080이다.
- 측정: `democued dev ocr --images eval/datasets/synthetic/images --labels eval/synthetic/labels ...`. 결과는 `docs/decisions/ocr-recognition-cer.md`.
- 화면이 무손실로 렌더링되어 실제 녹화보다 깨끗하다. 녹화 화질의 영향은 영상을 다시 압축해서 따로 쟀다.
- `asr/`는 4단계 비교 ①(의도한 말 vs 실제로 나온 말)의 정답이다. `sentences.tsv` 한 줄이 문장 하나이고, `spoken`을 `say -v Yuna`로 읽어 6초마다 하나씩 `eval/datasets/synthetic/asr/asr.m4a`에 넣는다. `expected`는 대본 기준으로 나와야 할 차이(`substituted:대본>발화`, `missing:대본`, `inserted:발화`)이고 `-`는 차이가 없어야 한다는 뜻이다. 숫자를 다르게 읽은 문장(`2회`/`두 번`, `3,000원`/`삼천 원`)은 차이가 없어야 한다. `timeline.json`의 `start`와 `end`는 문장을 읽기 시작하고 끝낸 초, `narration`은 대본(`script`), `spoken`은 실제로 읽은 문장이다. 다른 영상의 `timeline.json`과 같은 필드라서 `democued dev run --script`와 `dev bench --script`가 둘 다 읽는다. 다시 만들기: `asr/build.sh`.
