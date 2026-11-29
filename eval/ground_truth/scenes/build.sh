#!/usr/bin/env bash
# Writes the scene-change labels for the three synthetic demos and builds the 10-minute P1 input
# (design.md 9.4) with its labels. Videos go to eval/datasets/ (gitignored), labels next to this file.
# Usage: build.sh <synthetic_dir> <nunti.mp4>
#   <synthetic_dir>/<name>/<name>.mp4 and <synthetic_dir>/<name>/timeline.json for car, work, food
set -euo pipefail

src="$1"
nunti="$2"
root="$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
labels="$root/eval/ground_truth/scenes"
out="$root/eval/datasets/p1"
fps=30
p1_frames=18000  # 10 minutes at 30 fps
mkdir -p "$out"

frames_of() {
  ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames \
    -of csv=p=0 "$1"
}

# Neighbouring shots overlap by the crossfade, so transition i runs from shot i's start to shot
# i-1's end. Prints one JSON object per transition, shifted by $2 ms.
transitions() {
  jq -c --argjson off "$2" '. as $s | range(1; length) |
    {kind: "gradual", start_ms: ($off + ($s[.].start * 1000 | round)),
     end_ms: ($off + ($s[. - 1].end * 1000 | round))}' "$1"
}

# One entry per line, so label changes read well in a diff.
format_labels() {
  jq -r '"{\"transitions\": [",
    (.transitions | map("  " + tojson) | join(",\n")),
    "], \"unlabeled\": [",
    (.unlabeled | map("  " + tojson) | join(",\n")),
    "]}"'
}

for name in car work food; do
  transitions "$src/$name/timeline.json" 0 | jq -s '{transitions: ., unlabeled: []}' \
    | format_labels > "$labels/$name.json"
done

# The NUNTI recording is 2560x1440 at 24 fps; bring it to the P1 format once.
ffmpeg -y -v error -i "$nunti" -an -vf "scale=1920:1080:flags=lanczos,fps=$fps,setsar=1" \
  -c:v libx264 -crf 18 -pix_fmt yuv420p "$out/nunti_1080p30.mp4"

segments=(car work food nunti car work food nunti)
inputs=()
filter=""
transition_lines=""
unlabeled_lines=""
frame=0
for i in "${!segments[@]}"; do
  name="${segments[$i]}"
  if [[ "$name" == nunti ]]; then
    file="$out/nunti_1080p30.mp4"
  else
    file="$src/$name/$name.mp4"
  fi
  inputs+=(-i "$file")
  filter+="[$i:v]setsar=1[s$i];"
  start_ms=$((frame * 1000 / fps))
  n=$(frames_of "$file")
  n=$((frame + n > p1_frames ? p1_frames - frame : n))
  end_ms=$(((frame + n) * 1000 / fps))
  if ((i > 0)); then
    transition_lines+="{\"kind\":\"cut\",\"start_ms\":$start_ms,\"end_ms\":$start_ms}"$'\n'
  fi
  if [[ "$name" == nunti ]]; then
    unlabeled_lines+="{\"start_ms\":$start_ms,\"end_ms\":$end_ms}"$'\n'
  else
    transition_lines+="$(transitions "$src/$name/timeline.json" "$start_ms")"$'\n'
  fi
  frame=$((frame + n))
done
for i in "${!segments[@]}"; do filter+="[s$i]"; done
filter+="concat=n=${#segments[@]}:v=1:a=0[v]"

ffmpeg -y -v error "${inputs[@]}" -filter_complex "$filter" -map "[v]" -frames:v "$p1_frames" \
  -r "$fps" -c:v libx264 -crf 18 -pix_fmt yuv420p "$out/p1.mp4"

jq -n --slurpfile t <(printf '%s' "$transition_lines") --slurpfile u <(printf '%s' "$unlabeled_lines") \
  '{transitions: ($t | sort_by(.start_ms)), unlabeled: $u}' | format_labels > "$labels/p1.json"

echo "p1.mp4 frames: $(frames_of "$out/p1.mp4") (expected $p1_frames)" >&2
