#!/usr/bin/env bash
# Runs `democued dev analyze` (offline, speed=max) on every eval/compare variant whose labels match
# the glob, then scores the reports with `dev eval`. Logs and report.json go to <out>/<variant>/,
# and <out>/runs.tsv pairs each label file with its report.
# Usage: eval/compare/run.sh <out-dir> [variant-glob]   (DEMOCUED overrides the binary)
set -euo pipefail
root=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
cd "$root"
out=${1:?usage: run.sh <out-dir> [variant-glob]}
glob=${2:-*}
bin=${DEMOCUED:-build/release/bin/democued}
models=(--det models/ch_PP-OCRv4_det_mobile.onnx --rec models/korean_PP-OCRv5_rec_mobile.onnx
  --dict models/ppocrv5_korean_dict.txt --picture models/picture_pe_core_b16.onnx
  --model models/ggml-large-v3-turbo-q5_0.bin --kiwi models/kiwi)
mkdir -p "$out"
: > "$out/runs.tsv"
for labels in eval/compare/labels/$glob.json; do
  variant=$(basename "$labels" .json)
  args=(--video "$(jq -r .input.video "$labels")" --out "$out/$variant" --include-ok)
  tts=$(jq -r '.input.tts_audio // empty' "$labels")
  if [[ -n $tts ]]; then
    args+=(--tts-audio "$tts" --tts-offset-ms "$(jq -r .input.tts_offset_ms "$labels")")
  fi
  script=$(jq -r '.input.script // empty' "$labels")
  if [[ -n $script ]]; then
    args+=(--script-file "$script")
  fi
  "$bin" dev analyze "${args[@]}" "${models[@]}" > "$out/$variant.stdout" 2> "$out/$variant.stderr"
  printf '%s\t%s\n' "$labels" "$out/$variant/report.json" >> "$out/runs.tsv"
done
"$bin" dev eval --runs "$out/runs.tsv"
