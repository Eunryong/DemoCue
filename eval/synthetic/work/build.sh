#!/usr/bin/env bash
# Rebuilds the syn_work shot PNGs, narration, video and timeline.json from shots/*.html.
# Shot duration = narration + 1.0 s (min 3.5 s), rounded up to whole frames; 0.5 s crossfades.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
EVAL="$(cd "$HERE/../../.." && pwd)/eval"
IMG="$EVAL/datasets/synthetic/images"
OUT="$EVAL/datasets/synthetic/work"
CHROME="/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
FPS=30
XF=0.5
mkdir -p "$IMG" "$OUT"

NARR=(
  "팀 협업 서비스 모락을 소개합니다. 흩어진 일과 대화를 한 화면에 모았습니다."
  "칸반 보드에서는 할 일마다 진행 상태와 담당자, 마감일과 태그를 한눈에 확인할 수 있습니다."
  "주간 캘린더에서는 팀의 회의와 마감 일정을 시간대별로 나란히 놓고 함께 관리합니다."
  "작업 현황 표에서는 담당자별 진행률과 예상 시간, 마감일을 숫자로 정확하게 비교합니다."
  "작업 상세 화면에서는 체크리스트를 보면서 동료와 댓글로 바로 의견을 주고받을 수 있습니다."
  "공유 버튼을 누르면 초대 링크를 만들고 멤버마다 보기와 편집 권한을 따로 정할 수 있습니다."
  "로드맵 화면에서는 분기별 마일스톤과 작업 기간을 막대로 이어 전체 흐름을 파악합니다."
  "대시보드에서는 이번 달 완료율과 평균 처리 시간을 차트로 살펴보고 병목을 찾습니다."
  "알림 설정에서는 꼭 필요한 소식만 골라 받고 방해 금지 시간도 직접 정할 수 있습니다."
  "지금 모락으로 팀의 일을 더 가볍게 시작해 보세요. 시청해 주셔서 감사합니다."
)
N=${#NARR[@]}

DUR=()
for ((i = 0; i < N; i++)); do
  nn=$(printf %02d $((i + 1)))
  "$CHROME" --headless=new --disable-gpu --hide-scrollbars --force-device-scale-factor=1 \
    --window-size=1920,1080 --screenshot="$IMG/syn_work_$nn.png" "file://$HERE/shots/syn_work_$nn.html" 2>/dev/null
  say -v Yuna -r 190 -o "$OUT/shot$nn.aiff" "${NARR[$i]}"
  len=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$OUT/shot$nn.aiff")
  DUR+=("$(awk -v l="$len" -v f=$FPS 'BEGIN{d=l+1.0; if(d<3.5)d=3.5; n=int(d*f); if(n<d*f)n++; printf "%.6f", n/f}')")
done

inputs=() vf="" af="" prev="0:v" off=0 json="["
for ((i = 0; i < N; i++)); do
  nn=$(printf %02d $((i + 1)))
  d=${DUR[$i]}
  inputs+=(-loop 1 -framerate $FPS -t "$d" -i "$IMG/syn_work_$nn.png")
  start=$off
  end=$(awk -v s="$start" -v d="$d" 'BEGIN{printf "%.3f", s+d}')
  narr_json=${NARR[$i]//\"/\\\"}
  json+=$(printf '\n  {"shot": "%s", "start": %.3f, "end": %s, "image": "syn_work_%s.png", "narration": "%s"}' "$nn" "$start" "$end" "$nn" "$narr_json")
  [[ $i -lt $((N - 1)) ]] && json+=","
  # Each narration is padded to its shot's length minus the crossfade so it starts exactly when its shot starts.
  pad=$(awk -v d="$d" -v x=$XF -v last=$((i == N - 1)) 'BEGIN{printf "%.6f", last ? d : d-x}')
  af+="[$((N + i)):a]aresample=48000,aformat=channel_layouts=mono,apad=whole_dur=$pad,atrim=0:$pad[a$i];"
  off=$(awk -v o="$off" -v d="$d" -v x=$XF 'BEGIN{printf "%.6f", o+d-x}')
  if ((i > 0)); then
    xoff=$(awk -v s="$start" 'BEGIN{printf "%.6f", s}')
    vf+="[$prev][$i:v]xfade=transition=fade:duration=$XF:offset=$xoff[v$i];"
    prev="v$i"
  fi
done
json+=$'\n]\n'
for ((i = 0; i < N; i++)); do inputs+=(-i "$OUT/shot$(printf %02d $((i + 1))).aiff"); done
for ((i = 0; i < N; i++)); do af+="[a$i]"; done
af+="concat=n=$N:v=0:a=1[aout]"
vf+="[$prev]format=yuv420p[vout]"

ffmpeg -v error -y "${inputs[@]}" -filter_complex "$vf;$af" -map "[vout]" -map "[aout]" \
  -r $FPS -c:v libx264 -crf 18 -pix_fmt yuv420p -c:a aac -b:a 160k -movflags +faststart "$OUT/work.mp4"
printf '%s' "$json" > "$HERE/timeline.json"

for s in v:0 a:0; do
  ffprobe -v error -select_streams "$s" -show_entries stream=duration -of csv=p=0 "$OUT/work.mp4"
done
