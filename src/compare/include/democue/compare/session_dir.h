#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"
#include "democue/protocol/time.h"

namespace democue::compare {

// The inputs of an offline analysis (design.md 8.9), saved as analyze.json in the session log
// directory.
struct AnalyzeInput {
  std::string video;
  bool tts_audio = false;  // narration came from a separate TTS file, not the video's track
  std::int64_t tts_offset_ms = 0;
};

// summary.json, written when the session ends.
struct SessionSummary {
  std::int64_t wall_time_ms = 0;    // processing time, duration_ms
  std::uint64_t dropped_total = 0;  // every drop counter; 0 offline (9.7)
  std::int64_t asr_gap_ms = 0;      // audio the ASR skipped
};

// A session log directory (design.md 9.5) as the report reads it, finished or still being written.
struct SessionDir {
  std::string session_id;  // the directory name
  Snapshot snapshot;
  std::vector<TimedIntent> intents;   // intents.jsonl, the last line per intent_id, by id
  std::vector<std::string> script;    // script.txt, one sentence per line; empty without a script
  std::optional<AnalyzeInput> input;  // only when analyze.json exists
  std::optional<proto::WallClock> wall;   // session.json; offline sessions have none
  std::optional<SessionSummary> summary;  // none while the session runs: the report is partial
  std::int64_t media_end_ms = 0;  // summary.json, or the last event time while the session runs
  // scene_ocr lines skipped because the live log dropped their scene_start under backpressure.
  std::uint64_t ocr_skipped_scenes = 0;
};

// Reads scenes.jsonl and utterances.jsonl, and summary.json, session.json, intents.jsonl,
// analyze.json and script.txt when they exist. A last JSONL line without its newline is a write in
// progress and is left out. Throws std::runtime_error naming the file, and the line for JSONL, on
// missing or malformed input.
SessionDir read_session_dir(const std::filesystem::path& dir);

// analyze() of the session's narration units: the agent's intents when it checked any (an open
// end closes at the media end), else the script lines, else the heard sentences.
Report analyze_session(const SessionDir& session, const Thresholds& thresholds);

// The non-blank lines of a script file, one sentence each. Throws std::runtime_error naming the
// file, and the line for invalid UTF-8.
std::vector<std::string> read_script(const std::filesystem::path& file);

// Writes analyze.json and copies `script` to script.txt in `dir`. Throws on a write failure.
void write_analyze_inputs(const std::filesystem::path& dir, const AnalyzeInput& input,
                          const std::optional<std::filesystem::path>& script);

// Removes what an earlier run wrote to `dir` (the event logs, summary.json, report.json and an
// analysis's inputs) if present, so a run that fails partway leaves none of it to be read as its
// own. session.json, written by the daemon before the run, stays. Throws on a removal failure.
void remove_run_outputs(const std::filesystem::path& dir);

// kThresholds with the fields present in the JSON object in `file` replaced. Throws
// std::runtime_error naming the file for an unknown key, a wrong type or malformed JSON.
Thresholds read_thresholds(const std::filesystem::path& file);

}  // namespace democue::compare
