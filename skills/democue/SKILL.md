---
name: democue
description: Closed-loop demo video production and verification using the local DemoCue CLI. Use this skill whenever the user or agent is creating, recording, editing, or fixing a narrated demo video (app recording + TTS + subtitles), waiting for UI transitions before speaking, checking whether spoken narration matches the live or recorded screen, or iteratively fixing mismatches found in a demo video — even if they say "데모 영상 만들어줘", "데모 녹화하면서 싱크 맞춰줘", "화면이랑 안 맞는 부분 찾아서 고쳐줘", or "verify and fix this demo video".
---

# DemoCue — Closed-Loop Demo Production, Verification & Repair

DemoCue is a local C++ CLI (`democue` + sibling daemon `democued`) designed for **agents actively producing demo videos**. Instead of only reviewing a finished video at the end, use DemoCue inside the production loop to **synchronize app actions with narration, verify each scene as it is recorded, diagnose failures by cause, and fix the broken step immediately**.

Every command prints a single-line JSON envelope to `stdout` (`ok`, `data`, `error`, `meta`) and diagnostics to `stderr`.

## Binary & Models

Resolve the CLI binary and model directory before running commands:

```bash
DEMOCUE="${DEMOCUE_BIN:-$(command -v democue || echo ./build/release/bin/democue)}"
MODEL_DIR="${DEMOCUE_MODEL_DIR:-./models}"
```

- `democue` spawns its sibling `democued` in the same directory automatically.
- If missing, build from the DemoCue repository root:
  `cmake --build --preset release --target democue democued`
- Pass `--model-dir "$MODEL_DIR"` (or export `DEMOCUE_MODEL_DIR`) when running outside the DemoCue repository root.

---

## Core Loop 1: Real-Time Production, Sync & Repair (`start` → `wait-*` / `observe` → `check` → fix)

Use this loop when driving an app and recording/playing narration scene by scene.

### Step 1 — Start a session
```bash
"$DEMOCUE" start \
  --video-kind file --video /abs/path/to/stream_or_clip.mp4 \
  --audio-kind from_video \
  --speed 1 \
  --lang ko \
  --model-dir "$MODEL_DIR" \
  --out /tmp/democue-sessions
```
- Capture `meta.session_id` (`SESSION_ID`). Use `--lang en` for English narration.
- For a separate TTS track, use `--audio-kind file --audio /path/to/tts.wav [--audio-offset-ms N]`.

### Step 2 — Gate each scene before speaking (`wait-change` + `observe`)
Never start narration blindly after a UI action. Wait until the screen settles and confirms the expected UI is visible:

```bash
# Wait for transition animation to finish and OCR to complete
"$DEMOCUE" wait-change --session "$SESSION_ID" --stable --for-ms 500 --timeout-ms 15000

# Or wait for a specific UI label/state to appear before narrating
"$DEMOCUE" wait-change --session "$SESSION_ID" --text-appears "대시보드" --timeout-ms 15000

# Inspect what is actually on screen right now (OCR blocks + subtitles)
"$DEMOCUE" observe --session "$SESSION_ID" --include-subtitles
```
- If `wait-change` times out or `observe` does not show the expected screen, **fix the app action first** (retry click/navigation, wait longer for data load) before speaking.

### Step 3 — Verify each spoken line immediately (`wait-speech-end` + `check`)
After playing/recording a narration line from `T_START_MS` to `T_END_MS`:

```bash
"$DEMOCUE" wait-speech-end --session "$SESSION_ID" --timeout-ms 15000

"$DEMOCUE" check --session "$SESSION_ID" \
  --text "대시보드에서 주간 매출 차트를 확인합니다." \
  --start "$T_START_MS" --end "$T_END_MS" \
  --wait-final-ms 3000
```
- Inspect the returned verdict (`cause`, `evidence.speech`, `evidence.screen`).
- If `cause != "none"`, **apply the targeted repair from the Cause → Fix table below and re-record/re-check that scene** before moving on.

### Step 4 — Close and summarize (`stop` + `report`)
```bash
"$DEMOCUE" stop --session "$SESSION_ID"
"$DEMOCUE" report --session "$SESSION_ID" --out /tmp/democue-sessions
```

---

## Core Loop 2: Iterative Post-Render Verify & Fix (`analyze` → fix → re-render → `analyze`)

When producing a demo via script/timeline assembly (e.g. recorded clips + TTS audio + FFmpeg + subtitles):

1. **Run `analyze`** on the rendered candidate (pass `--script-file` whenever you have the intended script):
   ```bash
   "$DEMOCUE" analyze \
     --video /abs/path/to/draft_demo.mp4 \
     --script-file /abs/path/to/script.txt \
     --lang ko \
     --model-dir "$MODEL_DIR" \
     --out /tmp/democue-sessions
   ```
   (If TTS audio is separate, pass `--tts-audio <wav> [--tts-offset-ms <ms>]`.)
2. **Triage every item in `data.items[]`** by `cause` and timestamp `t.t_ms`.
3. **Fix the root cause** (edit script/TTS pronunciation, shift clip/audio timing, re-record the wrong screen, or fix subtitle sync) — do not just ignore actionable issues.
4. **Re-render and re-run `analyze`** until actionable issues (`content`, `screen_timing`, `tts`) reach `0` and `coverage.ocr_scene_ratio == 1.0`.
5. Use `democue report --session "$SESSION_ID" --out /tmp/democue-sessions --include-ok` to re-inspect or filter an existing run without rerunning OCR/ASR.

---

## Cause → Repair Decision Table

Use `cause` and `evidence` to choose the exact fix rather than guessing:

| `cause` | What went wrong | Evidence to inspect | How to fix |
|---|---|---|---|
| `tts` | Spoken TTS omitted or mispronounced script words | `evidence.speech.diffs` (`missing`, `substituted`), `intended_text` vs `heard_text` | Rewrite tricky tokens (acronyms, units, numbers) for TTS pronunciation or regenerate that TTS segment |
| `screen_timing` | Right screen exists, but narration and screen transition are out of sync | `evidence.screen.shift_probe.best_shift_ms` (positive = narration too early, negative = too late) | Adjust audio/clip offset by `best_shift_ms`, or add/trim `wait-change --stable` delay before speaking |
| `content` | Screen does not match narration (wrong page, missing UI state, or wrong action) | `evidence.screen.unmatched_terms`, `matched_terms`, `screen_top_text`, `scene_id` | Fix the app navigation/action and re-capture that scene, OR align script wording to the actual UI shown |
| `internal_consistency` | Contradiction inside the same screen (e.g., conflicting states/values) | Item `type: "internal_consistency"` evidence | Fix the app state/mock data and re-capture the scene |
| `off_screen` | Spoken words appear on no read screen (intro/outro greeting, or uncaptioned action with no visual motion) | `heard_text`, whether subtitles & visual motion exist | If it is an intentional intro/outro, pass `--hint none` in `check` or leave as informational; if it describes an on-screen action, ensure the action visibly happens on screen with synced subtitles |
| `unknown` | A scene in the window had no OCR (`no_ocr`) | `coverage.ocr_skipped_scenes` | Hold the screen still longer (`>= 300 ms`) before transitioning so OCR captures a clean keyframe |

---

## Command & Flag Quick Reference

- **Exit codes**: `0` (`ok: true`), `1` (runtime error — see `error.code`, `error.message`), `2` (invalid arguments).
- **`analyze`**: `--video <path>` (req), `--lang <ko|en>` (`ko`), `--tts-audio <path>`, `--tts-offset-ms <ms>`, `--script-file <path>`, `--out <dir>`, `--model-dir <dir>`, `--types <speech_fidelity,content_sync,internal_consistency>`, `--min-severity <0..1>`, `--include-ok`, `--limit <1..1000>`.
- **`start`**: `--video-kind file`, `--video <path>`, `--audio-kind <from_video|file>`, `--audio <path>` (with `file`), `--audio-offset-ms <ms>`, `--speed <0.1..8>` (`1`), `--lang <ko|en>`, `--script-file <path>`, `--out <dir>`, `--model-dir <dir>`.
- **`observe`**: `--session <id>`, `--at <time>`, `--include-subtitles`, `--min-confidence <0..1>`, `--max-blocks <1..500>`.
- **`wait-change`**: `--session <id>`, `--timeout-ms <0..60000>` (req), one of `--stable [--for-ms 500] [--no-require-ocr]` | `--scene-change [--after-scene N]` | `--text-appears <str> [--match fuzzy|contains|exact|regex] [--min-similarity 0.85]` | `--text-disappears <str>` | `--region-change <x,y,w,h> [--min-area-ratio 0.1]`.
- **`wait-speech-end`**: `--session <id>`, `--timeout-ms <0..60000>` (req), `--no-require-final`.
- **`check`**: `--session <id>`, `--text <str>` or `--text-file <path>`, `--start <time>` (req), `--end <time>`, `--hint <auto|none|...>`, `--wait-final-ms <0..10000>`.
- **`report`**: `--session <id>`, `--out <dir>`, plus `analyze` filter flags and `--cursor <str>`.
- **`stop`**: `--session <id>`, `--drain-timeout-ms <0..30000>` (`5000`).
