#!/bin/bash
# Rebuilds the car demo: shot PNGs, narration aiffs, car.mp4 and timeline.json.
# Usage: build.sh            (all steps)
set -euo pipefail
cd "$(dirname "$0")"
SRC=$PWD
IMG=$SRC/../../datasets/synthetic/images
OUT=$SRC/../../datasets/synthetic/car
CHROME="/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
XF=0.5    # crossfade length (s)
mkdir -p "$IMG" "$OUT"

NARR=(
"운전이 조금 더 즐거워지는 주행 동반자, 길벗과 마스코트 포롱을 지금부터 소개합니다."
"출발 전에는 포롱이 최근 주행 기록을 살펴보고 자주 가는 목적지를 먼저 추천해 줘요."
"서울숲을 고르면 도착 예정 시간과 남은 거리, 배터리 충전 상태를 한눈에 보여줘요."
"주행 중에는 현재 속도와 기어, 배터리 잔량을 멀리서도 잘 보이게 큰 글씨로 보여줘요."
"급가속이 감지되면 포롱이 운전자가 놀라지 않도록 부드러운 말투로 천천히 알려줘요."
"한 시간 넘게 달리면 가까운 쉼터를 찾아서 잠깐 쉬어 가자고 포롱이 먼저 제안해요."
"정차하면 영역별 운전 점수와 다음 주행에 도움이 되는 작은 팁을 함께 볼 수 있어요."
"설정 창에서는 음성 안내와 알림 방식, 화면 밝기를 원하는 대로 쉽게 바꿀 수 있어요."
"여정을 마치면 오늘 달린 거리와 시간, 운전 점수를 예쁜 카드 한 장으로 정리해요."
"길벗과 포롱이 늘 함께하는 길, 오늘도 안전하고 즐겁게 끝까지 달려 보세요."
)
N=${#NARR[@]}

# 1. PNGs (Chrome prints an "allocator" warning on stderr; harmless)
for ((i = 1; i <= N; i++)); do
  n=$(printf %02d "$i")
  "$CHROME" --headless=new --disable-gpu --hide-scrollbars --force-device-scale-factor=1 \
    --window-size=1920,1080 --screenshot="$IMG/syn_car_$n.png" "file://$SRC/shots/shot$n.html" 2>/dev/null
done

# 2. Narration and shot durations (narration + 1.0 s, at least 3.5 s)
DUR=()
for ((i = 1; i <= N; i++)); do
  n=$(printf %02d "$i")
  say -v Yuna -r 190 -o "$OUT/shot$n.aiff" "${NARR[$((i - 1))]}"
  a=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$OUT/shot$n.aiff")
  DUR+=("$(awk -v a="$a" 'BEGIN{d=a+1.0; if(d<3.5)d=3.5; printf "%.3f", d}')")
done

# Shot k starts when its crossfade-in begins: start_k = sum(dur_<k) - XF*(k-1).
START=() ; t=0
for ((i = 0; i < N; i++)); do
  START+=("$t")
  t=$(awk -v t="$t" -v d="${DUR[$i]}" -v x="$XF" 'BEGIN{printf "%.3f", t+d-x}')
done
TOTAL=$(awk -v t="$t" -v x="$XF" 'BEGIN{printf "%.3f", t+x}')

# 3. Video + audio
args=() ; vf="" ; af="" ; prev="[0:v]"
for ((i = 0; i < N; i++)); do
  n=$(printf %02d $((i + 1)))
  args+=(-loop 1 -framerate 30 -t "${DUR[$i]}" -i "$IMG/syn_car_$n.png")
done
for ((i = 0; i < N; i++)); do
  n=$(printf %02d $((i + 1)))
  args+=(-i "$OUT/shot$n.aiff")
done
for ((i = 1; i < N; i++)); do
  vf+="${prev}[$i:v]xfade=transition=fade:duration=$XF:offset=${START[$i]}[v$i];"
  prev="[v$i]"
done
mix=""
for ((i = 0; i < N; i++)); do
  ms=$(awk -v s="${START[$i]}" 'BEGIN{printf "%d", s*1000+0.5}')
  af+="[$((N + i)):a]aresample=48000,adelay=${ms}:all=1[a$i];"
  mix+="[a$i]"
done
af+="${mix}amix=inputs=$N:normalize=0,apad=whole_dur=$TOTAL,atrim=0:$TOTAL[aout]"
ffmpeg -y -v error "${args[@]}" -filter_complex "${vf}${prev}format=yuv420p[vout];$af" \
  -map "[vout]" -map "[aout]" -r 30 -c:v libx264 -crf 18 -pix_fmt yuv420p -c:a aac -b:a 160k \
  -t "$TOTAL" "$OUT/car.mp4"

# 4. timeline.json (times in the final video; neighbouring shots overlap by the crossfade)
{
  echo "["
  for ((i = 0; i < N; i++)); do
    n=$(printf %02d $((i + 1)))
    end=$(awk -v s="${START[$i]}" -v d="${DUR[$i]}" 'BEGIN{printf "%.3f", s+d}')
    sep=","; [ $((i + 1)) -eq "$N" ] && sep=""
    printf '  {"shot": "%s", "start": %s, "end": %s, "image": "syn_car_%s.png", "narration": "%s"}%s\n' \
      "$n" "${START[$i]}" "$end" "$n" "${NARR[$i]}" "$sep"
  done
  echo "]"
} > "$SRC/timeline.json"

for s in v a; do
  printf '%s: ' "$s"
  ffprobe -v error -select_streams "$s:0" -show_entries stream=duration -of csv=p=0 "$OUT/car.mp4"
done
echo "expected: $TOTAL"
