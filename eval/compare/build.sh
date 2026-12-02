#!/usr/bin/env bash
# Builds the stage-5 comparison eval sets E0-E4 (design.md 10.1) and E5 (picture sentences): media in eval/datasets/compare/
# (gitignored), labels in labels/, scripts in scripts/. Sources: eval/synthetic/<app>/timeline.json,
# the narration aiffs and videos in eval/datasets/synthetic/<app>/, e2_swaps.tsv, e3_edits.tsv and
# e4/<app>/ (shot HTML + scenes.json). Every run regenerates everything it builds.
# Usage: build.sh [all|scripts|e0|e1|e2|e3|e4|e5|verify]   (all = every set, then verify; e1 shifts the
# narration mix that e0 writes, so run e0 first)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
SYN="$REPO/eval/synthetic"
SRC="$REPO/eval/datasets/synthetic"
OUT="$REPO/eval/datasets/compare"
REL=eval/datasets/compare
CHROME="/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
APPS=(car work food)
SHIFTS=(3 5 10)       # design.md 10.1 [확정]
MARGIN_MS=300         # silence a moved or re-synthesized line leaves before the next line starts
E4_STILL=4.0
E4_XF=0.5
FPS=30
ONSET_TOL_MS=150

JQ_LIB='
def unit($l; $heard; $s; $e; $type; $cause):
  {line: $l.line, text: $l.text, heard_text: $heard, t_start_ms: $s, t_end_ms: $e,
   expected_type: $type, expected_cause: $cause};
def record($variant; $set; $video; $tts; $offset; $script; $units; $scenes):
  {variant: $variant, set: $set, app: .app, split: (if .app == "car" then "tune" else "eval" end),
   input: {video: $video, tts_audio: $tts, tts_offset_ms: $offset, script: $script},
   units: $units, scenes: $scenes};
def scenes: [.lines[] | {shot, t_start_ms: .shot_start, t_end_ms: .shot_end, expected_findings: []}];
def slot_end($i): if $i + 1 < (.lines | length) then .lines[$i + 1].start - $margin else .video_ms end;
def fits($line; $i; $e):
  if $e > slot_end($i) then error("line \($line) at slot \($i) ends at \($e) ms, after \(slot_end($i))")
  else . end;
def e0: [.lines[] | unit(.; .text; .start; .start + .dur; "none"; [])];
# The shot playing at time t: the last one that has started.
def shot_at($t): [.lines[] | select(.shot_start <= $t)] | length - 1;
# A line spoken early while the shot before its own is playing announces the next step, which is
# not a mismatch (owner decision 2026-12-02); further ahead, or late, it is.
def announces($l; $s): $s < $l.start and ($l.line - shot_at($s)) <= 1;
def e1($shift): . as $b | .video_ms as $v | [.lines[] | (.start + $shift) as $s | ($s + .dur) as $e
  | . as $l | ($s < 0 or $e > $v) as $cut | ($b | announces($l; $s)) as $early
  | unit(.; (if $e <= 0 or $s >= $v then "" else .text end);
      ([[$s, 0] | max, $v] | min); ([[$e, 0] | max, $v] | min);
      (if $cut then "excluded" elif $early then "none" else "content_sync" end);
      (if $cut or $early then [] else ["screen_timing", "tts"] end))
    + {detectable: (($s >= .shot_start - 1000 and $e <= .shot_end + 1000) | not)}];
def e2($pairs): . as $b
  | if ($pairs | flatten | length) != ($pairs | flatten | unique | length) then error("a line is in two swaps")
    elif ($pairs | any((.[0] - .[1]) | fabs == 1) | not) then error("no adjacent swap")
    elif ($pairs | any(($b.lines[.[0]].start - $b.lines[.[1]].start) | fabs > 10000) | not)
      then error("no swap more than 10 s apart")
    else . end
  | ($pairs | map(., reverse) | map({key: (.[0] | tostring), value: .[1]}) | from_entries) as $slot
  | [.lines[] | ($slot[.line | tostring] // .line) as $i | $b.lines[$i].start as $s
    | . as $l | ($b | fits($l.line; $i; $s + $l.dur)) as $_
    | if $i == .line or $i == .line - 1 then unit(.; .text; $s; $s + .dur; "none"; [])
      else unit(.; .text; $s; $s + .dur; "content_sync"; ["screen_timing", "content"]) end];
def tokens: gsub("[.,!?]"; "") | split(" ") | map(select(. != ""));
def check_diffs($spoken; $diffs): tokens
  | reduce $diffs[] as $d (.;
      ($d | capture("^(?<k>substituted|missing):(?<a>[^>]+)(>(?<b>.+))?$")) as $m | index($m.a) as $i
      | if $i == null then error("diff word not in script: \($d)")
        elif $m.k == "missing" then del(.[$i]) else .[$i] = $m.b end)
  | if . != ($spoken | tokens) then error("diffs do not turn the script into: \($spoken)") else . end;
def e3($edits): . as $b | ($edits | map({key: (.line | tostring), value: .}) | from_entries) as $ed
  | [.lines[] | $ed[.line | tostring] as $x
    | if $x == null then unit(.; .text; .start; .start + .dur; "none"; [])
      else (.text | check_diffs($x.spoken; $x.diffs)) as $_ | . as $l | ($b | fits($l.line; $l.line; $l.start + $x.dur)) as $_
        | unit(.; $x.spoken; .start; .start + $x.dur; "speech_fidelity"; ["tts"]) + {expected_diffs: $x.diffs}
      end];
def e5($edits): . as $b | ($edits | map({key: (.line | tostring), value: .}) | from_entries) as $ed
  | [.lines[] | $ed[.line | tostring] as $x
    | if $x == null then unit(.; .text; .start; .start + .dur; "none"; [])
      else . as $l | ($b | fits($l.line; $l.line; $l.start + $x.dur)) as $_
        | unit({line: .line, text: $x.spoken}; $x.spoken; .start; .start + $x.dur; $x.expected;
            (if $x.expected == "none" then [] else ["content"] end))
      end];
def e4($scenes; $still; $step):
  [$scenes | to_entries[] | {shot: .value.shot, t_start_ms: (.key * $step), t_end_ms: (.key * $step + $still),
    expected_findings: .value.expected_findings}];
'

ms() { awk -v s="$1" 'BEGIN{printf "%d", s * 1000 + 0.5}'; }
dur() { ffprobe -v error -show_entries format=duration -of csv=p=0 "$1"; }
stream_dur() { ffprobe -v error -select_streams "$2:0" -show_entries stream=duration -of csv=p=0 "$1"; }
aiff() { printf '%s/%s/shot%02d.aiff' "$SRC" "$1" $(($2 + 1)); }
ff() { ffmpeg -nostdin -y -v error "$@"; }
# readarr <name>: stdin lines into array <name> (bash 3.2 has no mapfile).
readarr() { local l; eval "$1=()"; while IFS= read -r l; do eval "$1+=(\"\$l\")"; done; }

# Per-app facts every set derives from: script lines, narration start and length, shot spans.
base() {
  local app=$1 d=() i
  for ((i = 0; i < 10; i++)); do d+=("$(ms "$(dur "$(aiff "$app" "$i")")")"); done
  jq --arg app "$app" --argjson d "[$(IFS=,; echo "${d[*]}")]" \
    --argjson v "$(ms "$(stream_dur "$SRC/$app/$app.mp4" v)")" \
    '{app: $app, video_ms: $v, lines: [to_entries[] | {line: .key, text: .value.narration,
      start: (.value.start * 1000 | round), dur: $d[.key], shot: .value.shot,
      shot_start: (.value.start * 1000 | round), shot_end: (.value.end * 1000 | round)}]}' \
    "$SYN/$app/timeline.json" > "$OUT/base/$app.json"
  [[ $(jq '.lines | length' "$OUT/base/$app.json") == 10 ]]
}

# write_label <app> [jq args...] <jq expression building the label from the base record>
write_label() {
  local app=$1 expr=${!#} tmp="$OUT/label.tmp"
  jq --argjson margin "$MARGIN_MS" "${@:2:$#-2}" "$JQ_LIB $expr" "$OUT/base/$app.json" > "$tmp"
  mv "$tmp" "$HERE/labels/$(jq -r .variant "$tmp").json"
}

# mix <out.wav> <total s> <file@ms>...: narration files placed at the given ms, 48 kHz mono 16-bit.
# The lines never overlap, so each is padded with silence up to the next start and the pieces are
# concatenated. amix gave outputs that differed by an LSB between runs (its inputs arrive in varying order).
mix() {
  local out=$1 total=$2 inputs=() fc="" pieces="" i=0 n=0 p at end len placed
  local fmt="aresample=48000,aformat=sample_fmts=flt:channel_layouts=mono"
  shift 2
  readarr placed < <(printf '%s\n' "$@" | sort -t@ -k2 -n)
  end=$(awk -v s="$total" 'BEGIN{printf "%d", s * 48000 + 0.5}')
  at=$((${placed[0]##*@} * 48))
  if ((at > 0)); then fc+="anullsrc=r=48000:cl=mono,$fmt,atrim=end_sample=$at[s];"; pieces+="[s]"; n=1; fi
  for ((i = 0; i < ${#placed[@]}; i++)); do
    p=${placed[$i]}
    inputs+=(-i "${p%@*}")
    if ((i + 1 < ${#placed[@]})); then at=$((${placed[$((i + 1))]##*@} * 48)); else at=$end; fi
    len=$((at - ${p##*@} * 48))
    fc+="[$i:a]$fmt,apad=whole_len=$len,atrim=end_sample=$len[a$i];"
    pieces+="[a$i]"; n=$((n + 1))
  done
  ff "${inputs[@]}" -filter_complex "${fc}${pieces}concat=n=$n:v=0:a=1[a]" -map "[a]" -c:a pcm_s16le "$out"
}

# mux <video> <audio> <out.mp4> [audio filter]: the video stream copied, the audio encoded like the originals.
mux() {
  local af=()
  [[ -n ${4:-} ]] && af=(-af "$4")
  ff -i "$1" -i "$2" -map 0:v:0 -map 1:a:0 -c:v copy ${af[@]+"${af[@]}"} -c:a aac -b:a 160k "$3"
}

# placements <app> <label> [line=file...]: file@ms for every unit, the original aiff unless overridden.
placements() {
  local app=$1 lab=$2 line t f o; shift 2
  while read -r line t; do
    f=$(aiff "$app" "$line")
    for o in "$@"; do [[ ${o%%=*} == "$line" ]] && f=${o#*=}; done
    echo "$f@$t"
  done < <(jq -r '.units[] | "\(.line) \(.t_start_ms)"' "$lab")
}

build_scripts() {
  local app
  for app in "${APPS[@]}"; do jq -r '.[].narration' "$SYN/$app/timeline.json" > "$HERE/scripts/$app.txt"; done
}

build_e0() {
  local app T d
  for app in "${APPS[@]}"; do
    T=$(stream_dur "$SRC/$app/$app.mp4" v)
    write_label "$app" 'record("e0_\(.app)"; "E0"; "eval/datasets/synthetic/\(.app)/\(.app).mp4"; null; 0;
      "eval/compare/scripts/\(.app).txt"; e0; scenes)'
    d="$OUT/e0tts_$app"; mkdir -p "$d"
    ff -i "$SRC/$app/$app.mp4" -map 0:v:0 -c:v copy -an "$d/video.mp4"
    write_label "$app" 'record("e0tts_\(.app)"; "E0"; "'$REL'/e0tts_\(.app)/video.mp4"; "'$REL'/e0tts_\(.app)/tts.wav"; 0;
      "eval/compare/scripts/\(.app).txt"; e0; scenes)'
    readarr P < <(placements "$app" "$HERE/labels/e0tts_$app.json")
    mix "$d/tts.wav" "$T" "${P[@]}"
  done
  d="$OUT/e0tts_off_car"; mkdir -p "$d"
  cp "$OUT/e0tts_car/video.mp4" "$d/video.mp4"
  ff -i "$OUT/e0tts_car/tts.wav" -af adelay=1000:all=1 -c:a pcm_s16le "$d/tts.wav"
  write_label car 'record("e0tts_off_car"; "E0"; "'$REL'/e0tts_off_car/video.mp4"; "'$REL'/e0tts_off_car/tts.wav"; -1000;
    "eval/compare/scripts/car.txt"; e0; scenes)'
}

build_e1() {
  local app s sign v T filt
  for app in "${APPS[@]}"; do
    T=$(stream_dur "$SRC/$app/$app.mp4" v)
    for s in "${SHIFTS[@]}"; do
      for sign in p m; do
        v="e1_${app}_$sign$s"; mkdir -p "$OUT/$v"
        if [[ $sign == p ]]; then filt="adelay=$((s * 1000)):all=1"; else filt="atrim=start=$s,asetpts=PTS-STARTPTS"; fi
        mux "$SRC/$app/$app.mp4" "$OUT/e0tts_$app/tts.wav" "$OUT/$v/video.mp4" "$filt,apad=whole_dur=$T,atrim=0:$T"
        write_label "$app" --argjson shift "$([[ $sign == p ]] && echo $((s * 1000)) || echo $((-s * 1000)))" \
          'record("'$v'"; "E1"; "'$REL'/'$v'/video.mp4"; null; 0; "eval/compare/scripts/\(.app).txt"; e1($shift); scenes)'
      done
    done
  done
}

build_e2() {
  local app v T pairs
  for app in "${APPS[@]}"; do
    v="e2_$app"; mkdir -p "$OUT/$v"
    T=$(stream_dur "$SRC/$app/$app.mp4" v)
    pairs=$(awk -F'\t' -v a="$app" '$1 == a {printf "%s[%s,%s]", (n++ ? "," : ""), $2, $3}' "$HERE/e2_swaps.tsv")
    write_label "$app" --argjson pairs "[$pairs]" \
      'record("'$v'"; "E2"; "'$REL'/'$v'/video.mp4"; null; 0; "eval/compare/scripts/\(.app).txt"; e2($pairs); scenes)'
    readarr P < <(placements "$app" "$HERE/labels/$v.json")
    mix "$OUT/$v/narration.wav" "$T" "${P[@]}"
    mux "$SRC/$app/$app.mp4" "$OUT/$v/narration.wav" "$OUT/$v/video.mp4"
  done
}

build_e3() {
  local app v T line spoken diffs f edits over
  for app in "${APPS[@]}"; do
    v="e3_$app"; mkdir -p "$OUT/$v"
    T=$(stream_dur "$SRC/$app/$app.mp4" v)
    edits=() over=()
    while IFS=$'\t' read -r _ line spoken diffs; do
      f=$(printf '%s/line%02d.aiff' "$OUT/$v" "$line")
      say -v Yuna -r 190 -o "$f" "$spoken"
      edits+=("$(jq -cn --argjson l "$line" --arg s "$spoken" --arg d "$diffs" --argjson ms "$(ms "$(dur "$f")")" \
        '{line: $l, spoken: $s, diffs: ($d | split(" ")), dur: $ms}')")
      over+=("$line=$f")
    done < <(awk -F'\t' -v a="$app" '$1 == a' "$HERE/e3_edits.tsv")
    write_label "$app" --argjson edits "[$(IFS=,; echo "${edits[*]}")]" \
      'record("'$v'"; "E3"; "'$REL'/'$v'/video.mp4"; null; 0; "eval/compare/scripts/\(.app).txt"; e3($edits); scenes)'
    readarr P < <(placements "$app" "$HERE/labels/$v.json" "${over[@]}")
    mix "$OUT/$v/narration.wav" "$T" "${P[@]}"
    mux "$SRC/$app/$app.mp4" "$OUT/$v/narration.wav" "$OUT/$v/video.mp4"
  done
}

# The original video with some lines re-synthesized as picture sentences (e5_pictures.tsv). The
# script holds the new lines, so comparison 1 passes and only comparison 2 is tested.
build_e5() {
  local app v T line spoken expected f edits over
  for app in "${APPS[@]}"; do
    v="e5_$app"; mkdir -p "$OUT/$v"
    T=$(stream_dur "$SRC/$app/$app.mp4" v)
    edits=() over=()
    while IFS=$'\t' read -r _ line spoken expected; do
      f=$(printf '%s/line%02d.aiff' "$OUT/$v" "$line")
      say -v Yuna -r 190 -o "$f" "$spoken"
      edits+=("$(jq -cn --argjson l "$line" --arg s "$spoken" --arg e "$expected" --argjson ms "$(ms "$(dur "$f")")" \
        '{line: $l, spoken: $s, expected: $e, dur: $ms}')")
      over+=("$line=$f")
    done < <(awk -F'\t' -v a="$app" '$1 == a' "$HERE/e5_pictures.tsv")
    write_label "$app" --argjson edits "[$(IFS=,; echo "${edits[*]}")]" \
      'record("'$v'"; "E5"; "'$REL'/'$v'/video.mp4"; null; 0; "eval/compare/scripts/'$v'.txt"; e5($edits); scenes)'
    jq -r '.units[].text' "$HERE/labels/$v.json" > "$HERE/scripts/$v.txt"
    readarr P < <(placements "$app" "$HERE/labels/$v.json" "${over[@]}")
    mix "$OUT/$v/narration.wav" "$T" "${P[@]}"
    mux "$SRC/$app/$app.mp4" "$OUT/$v/narration.wav" "$OUT/$v/video.mp4"
  done
}

build_e4() {
  local app d shots n i k off total vf inputs
  for app in "${APPS[@]}"; do
    d="$OUT/e4_$app"; mkdir -p "$d"
    readarr shots < <(jq -r '.[].shot' "$HERE/e4/$app/scenes.json")
    n=${#shots[@]}
    inputs=()
    for i in "${shots[@]}"; do
      # A window of exactly 1080 px sometimes captures the bottom strip half painted (clipped
      # subtitle), so render taller and crop.
      "$CHROME" --headless=new --disable-gpu --hide-scrollbars --force-device-scale-factor=1 \
        --window-size=1920,1200 --screenshot="$d/tall.png" "file://$HERE/e4/$app/shot$i.html" >/dev/null 2>&1
      ff -i "$d/tall.png" -vf crop=1920:1080:0:0 "$d/shot$i.png"
      inputs+=(-loop 1 -framerate $FPS -t $E4_STILL -i "$d/shot$i.png")
    done
    rm -f "$d/tall.png"
    total=$(awk -v n="$n" -v s=$E4_STILL -v x=$E4_XF 'BEGIN{printf "%.3f", n * s - (n - 1) * x}')
    vf="[0:v]format=yuv420p,setsar=1[x0];"
    for ((k = 1; k < n; k++)); do
      off=$(awk -v k="$k" -v s=$E4_STILL -v x=$E4_XF 'BEGIN{printf "%.3f", k * (s - x)}')
      vf+="[$k:v]format=yuv420p,setsar=1[s$k];[x$((k - 1))][s$k]xfade=transition=fade:duration=$E4_XF:offset=$off[x$k];"
    done
    ff "${inputs[@]}" -f lavfi -t "$total" -i anullsrc=r=48000:cl=mono -filter_complex "${vf%;}" \
      -map "[x$((n - 1))]" -map "$n:a" -r $FPS -c:v libx264 -crf 18 -pix_fmt yuv420p -c:a aac -b:a 160k \
      -t "$total" "$d/video.mp4"
    write_label "$app" --slurpfile sc "$HERE/e4/$app/scenes.json" \
      --argjson still "$(ms $E4_STILL)" --argjson step "$(ms "$(awk -v s=$E4_STILL -v x=$E4_XF 'BEGIN{print s - x}')")" \
      'record("e4_\(.app)"; "E4"; "'$REL'/e4_\(.app)/video.mp4"; null; 0; null; []; e4($sc[0]; $still; $step))'
  done
}

# Speech onsets: 0 when the audio starts with sound, then the end of every silence of 0.2 s or more.
onsets() {
  ffmpeg -nostdin -i "$1" -map 0:a:0 -af silencedetect=n=-40dB:d=0.2 -f null - 2>&1 |
    awk '/silence_start/ {if (!seen && $NF + 0 > 0.001) print 0; seen = 1}
         /silence_end/ {seen = 1; for (i = 1; i <= NF; i++) if ($i == "silence_end:") print $(i + 1)}
         END {if (!seen) print 0}'
}

# residual_db <audio> <start ms> <source aiff>: RMS of the audio minus the source placed at start.
# About -70 dB (AAC) or below when that exact file sits there; about -14 dB for another line or a 20 ms slip.
residual_db() {
  ffmpeg -nostdin -nostats -ss "$(awk -v m="$2" 'BEGIN{print m / 1000}')" -i "$1" -i "$3" -filter_complex \
    "[0:a]aresample=48000,aformat=channel_layouts=mono[a];[1:a]aresample=48000,aformat=channel_layouts=mono,volume=-1[b];[a][b]amix=inputs=2:normalize=0:duration=shortest,astats=reset=0[o]" \
    -map "[o]" -f null - 2>&1 | awk '/RMS level dB/ {v = $NF} END {print v}'
}

# Checks every label against its media: onset within ONSET_TOL_MS, the labelled file at the labelled
# time (residual), and video and audio durations within one AAC frame.
verify() {
  local lab v app video audio off vd ad on res n mx r line t same src db worst fail=0
  printf '%-16s %5s %13s %15s %9s %9s %s\n' variant units max_onset_ms max_residual_dB video_s audio_s result
  for lab in "$HERE"/labels/*.json; do
    v=$(jq -r .variant "$lab"); app=$(jq -r .app "$lab")
    video="$REPO/$(jq -r .input.video "$lab")"
    audio="$REPO/$(jq -r '.input.tts_audio // .input.video' "$lab")"
    off=$(jq -r .input.tts_offset_ms "$lab")
    vd=$(stream_dur "$video" v)
    if [[ $audio == "$video" ]]; then ad=$(stream_dur "$video" a)
    else ad=$(awk -v d="$(dur "$audio")" -v o="$off" 'BEGIN{printf "%.6f", d + o / 1000}'); fi
    on=$(onsets "$audio" | jq -sc .)
    res=$(jq -r --argjson on "$on" --argjson off "$off" --argjson tol $ONSET_TOL_MS --argjson vd "$vd" --argjson ad "$ad" '
      [.units[] | select(.expected_type != "excluded") | (.t_start_ms - $off) as $t
        | [$on[] | . * 1000 - $t | fabs] | min | round] as $err
      | "\($err | length) \($err | max // 0) \(if ($err | all(. <= $tol)) and (($vd - $ad) | fabs) <= 0.025 then "ok" else "FAIL" end)"' "$lab")
    read -r n mx r <<< "$res"
    worst=-200
    # The originals (e0_<app>) place some lines at fractional ms, which the ms labels cannot express;
    # a 0.3 ms slip already breaks the cancellation, so only media built here gets the residual check.
    [[ $(jq -r .input.video "$lab") == $REL/* ]] && while read -r line t same; do
      # A line re-synthesized here (E3, E5) has its own file; E5 keeps its text equal to what is heard.
      src=$(printf '%s/%s/line%02d.aiff' "$OUT" "$v" "$line")
      [[ $same == true && ! -f $src ]] && src=$(aiff "$app" "$line")
      db=$(residual_db "$audio" "$t" "$src")
      worst=$(awk -v a="$worst" -v b="$db" 'BEGIN{printf "%.1f", (b > a) ? b : a}')
    done < <(jq -r --argjson off "$off" '.units[] | select(.expected_type != "excluded")
      | "\(.line) \(.t_start_ms - $off) \(.heard_text == .text)"' "$lab")
    awk -v w="$worst" 'BEGIN{exit !(w > -40)}' && r=FAIL
    [[ $worst == -200* ]] && worst=-
    printf '%-16s %5s %13s %15s %9.3f %9.3f %s\n' "$v" "$n" "$mx" "$worst" "$vd" "$ad" "$r"
    [[ $r == ok ]] || fail=1
  done
  return $fail
}

main() {
  local cmd=${1:-all} app
  mkdir -p "$OUT/base" "$HERE/labels" "$HERE/scripts"
  for app in "${APPS[@]}"; do base "$app"; done
  case $cmd in
    scripts) build_scripts ;;
    e0 | e1 | e2 | e3 | e4 | e5) "build_$cmd" ;;
    verify) verify ;;
    all) build_scripts; build_e0; build_e1; build_e2; build_e3; build_e4; build_e5; verify ;;
    *) echo "usage: $0 [all|scripts|e0|e1|e2|e3|e4|e5|verify]" >&2; exit 2 ;;
  esac
}

main "$@"
