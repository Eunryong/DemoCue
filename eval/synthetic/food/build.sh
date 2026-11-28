#!/bin/bash
# Rebuilds shot PNGs, narration audio, food.mp4 and timeline.json from shots/*.html.
# Needs: headless Google Chrome, ffmpeg/ffprobe, macOS `say` (voice Yuna), python3.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
EVAL="$(cd "$HERE/../.." && pwd)"
IMG="$EVAL/datasets/synthetic/images"
AV="$EVAL/datasets/synthetic/food"
CHROME="/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
XF=0.5      # crossfade seconds
FPS=30
mkdir -p "$IMG" "$AV"

# Narration = subtitle text burned into each shots/shotNN.html (keep both in sync).
NARR=(
"모락은 동네 맛집 음식을 줄 서지 않고 미리 주문해서 매장에서 바로 픽업하는 앱입니다."
"홈 화면에서는 검색창과 카테고리 칩으로 지금 먹고 싶은 메뉴를 바로 찾을 수 있어요."
"가게 목록에서는 별점과 리뷰 수, 내 위치에서의 거리, 예상 시간을 한눈에 비교합니다."
"메뉴를 고르면 맵기 단계와 추가 토핑 같은 옵션을 원하는 대로 선택할 수 있어요."
"장바구니에서는 쿠폰 할인이 적용된 금액과 최종 결제 금액을 한 번 더 확인합니다."
"결제 수단과 픽업 시간을 확인하고 결제하기 버튼을 누르면 주문이 가게로 바로 접수됩니다."
"주문 진행 상황은 접수부터 조리 중, 픽업 대기, 픽업 완료까지 단계별로 실시간 안내돼요."
"음식이 준비되면 알림이 오고, 매장에서는 주문 번호만 말하면 바로 받을 수 있어요."
"픽업을 마친 뒤에는 별점과 사진으로 솔직한 리뷰를 남겨 다른 손님을 도울 수 있어요."
"지금 모락을 내려받고 첫 픽업 주문에서 삼천 원 할인 쿠폰을 바로 받아 보세요."
)
N=${#NARR[@]}

# 1. Render PNGs and narration, compute shot durations (narration + 1.0 s, min 3.5 s).
DURS=()
for ((i = 0; i < N; i++)); do
  nn=$(printf %02d $((i + 1)))
  "$CHROME" --headless=new --disable-gpu --hide-scrollbars --force-device-scale-factor=1 \
    --window-size=1920,1080 --screenshot="$IMG/syn_food_$nn.png" "file://$HERE/shots/shot$nn.html" >/dev/null 2>&1
  say -v Yuna -r 190 -o "$AV/shot$nn.aiff" "${NARR[$i]}"
  a=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$AV/shot$nn.aiff")
  DURS+=("$(python3 -c "print(f'{max($a + 1.0, 3.5):.3f}')")")
done

# 2. Timeline (start of shot k = sum of earlier durations minus one crossfade per transition).
python3 - "$HERE/timeline.json" "$XF" "${DURS[@]}" -- "${NARR[@]}" <<'PY'
import json, sys
out, xf = sys.argv[1], float(sys.argv[2])
rest = sys.argv[3:]
sep = rest.index("--")
durs, narr = [float(d) for d in rest[:sep]], rest[sep + 1:]
t, tl = 0.0, []
for k, (d, s) in enumerate(zip(durs, narr)):
    tl.append({"shot": f"{k+1:02d}", "start": round(t, 3), "end": round(t + d, 3),
               "image": f"syn_food_{k+1:02d}.png", "narration": s})
    t += d - xf
json.dump(tl, open(out, "w"), ensure_ascii=False, indent=2)
open(out, "a").write("\n")
PY

# 3. Video + audio in one ffmpeg pass.
DL=$(IFS=,; echo "${DURS[*]}")
ARGS=(); VF=""; AF=""
for ((i = 0; i < N; i++)); do
  nn=$(printf %02d $((i + 1)))
  ARGS+=(-loop 1 -framerate $FPS -t "${DURS[$i]}" -i "$IMG/syn_food_$nn.png")
done
for ((i = 0; i < N; i++)); do
  nn=$(printf %02d $((i + 1)))
  ARGS+=(-i "$AV/shot$nn.aiff")
done
for ((i = 0; i < N; i++)); do
  VF+="[$i:v]format=yuv420p,setsar=1[v$i];"
done
prev="v0"
for ((i = 1; i < N; i++)); do
  off=$(python3 -c "d=[$DL]; print(f'{sum(d[:$i]) - $i*$XF:.3f}')")
  VF+="[$prev][v$i]xfade=transition=fade:duration=$XF:offset=$off[x$i];"
  prev="x$i"
done
total=$(python3 -c "d=[$DL]; print(f'{sum(d) - (len(d)-1)*$XF:.3f}')")
AMIX=""
for ((i = 0; i < N; i++)); do
  st=$(python3 -c "d=[$DL]; print(int(round((sum(d[:$i]) - $i*$XF)*1000)))")
  AF+="[$((N + i)):a]aresample=48000,aformat=channel_layouts=mono,adelay=$st[a$i];"
  AMIX+="[a$i]"
done
AF+="${AMIX}amix=inputs=$N:normalize=0:duration=longest,apad=whole_dur=$total,atrim=0:$total[aout]"
ffmpeg -v error -y "${ARGS[@]}" -filter_complex "$VF[${prev}]null[vout];$AF" \
  -map "[vout]" -map "[aout]" -r $FPS -c:v libx264 -crf 18 -pix_fmt yuv420p \
  -c:a aac -b:a 160k -t "$total" "$AV/food.mp4"

vd=$(ffprobe -v error -select_streams v:0 -show_entries stream=duration -of csv=p=0 "$AV/food.mp4")
ad=$(ffprobe -v error -select_streams a:0 -show_entries stream=duration -of csv=p=0 "$AV/food.mp4")
echo "food.mp4 video=${vd}s audio=${ad}s expected=${total}s" >&2
python3 -c "import sys; sys.exit(0 if abs($vd - $ad) <= 0.2 else 1)" || { echo "video/audio duration mismatch" >&2; exit 1; }
