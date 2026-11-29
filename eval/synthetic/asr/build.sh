#!/usr/bin/env bash
# Builds the comparison-1 audio: each `spoken` line of sentences.tsv read by `say -v Yuna`, one
# sentence every 6 s from 0.5 s, mixed to asr.m4a in eval/datasets/synthetic/asr/ (gitignored).
# Writes timeline.json next to this file: each sentence's start and end (s) and the script line as
# `narration`, the field name of the demo timelines.
set -euo pipefail
cd "$(dirname "$0")"
src=$PWD
out=$src/../../datasets/synthetic/asr
slot=6.0
lead=0.5
mkdir -p "$out"

inputs=() filters="" mix="" entries=()
i=0
while IFS=$'\t' read -r script spoken expected; do
  [[ $script == \#* ]] && continue
  n=$(printf %02d $((i + 1)))
  say -v Yuna -r 190 -o "$out/s$n.aiff" "$spoken"
  dur=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$out/s$n.aiff")
  start=$(awk -v i="$i" -v s="$slot" -v l="$lead" 'BEGIN{printf "%.3f", l + i * s}')
  ms=$(awk -v s="$start" 'BEGIN{printf "%d", s * 1000 + 0.5}')
  inputs+=(-i "$out/s$n.aiff")
  filters+="[$i:a]aresample=48000,adelay=${ms}:all=1[a$i];"
  mix+="[a$i]"
  entries+=("$(jq -cn --arg s "$script" --arg p "$spoken" --arg e "$expected" \
    --argjson st "$start" --argjson d "$dur" \
    '{start: $st, end: (($st + $d) * 1000 | round / 1000), narration: $s, spoken: $p, expected: $e}')")
  i=$((i + 1))
done < sentences.tsv

total=$(awk -v n="$i" -v s="$slot" -v l="$lead" 'BEGIN{printf "%.3f", l + n * s}')
ffmpeg -y -v error "${inputs[@]}" \
  -filter_complex "${filters}${mix}amix=inputs=$i:normalize=0,apad=whole_dur=$total,atrim=0:$total[aout]" \
  -map "[aout]" -c:a aac -b:a 160k "$out/asr.m4a"
printf '%s\n' "${entries[@]}" | jq -s . > "$src/timeline.json"
