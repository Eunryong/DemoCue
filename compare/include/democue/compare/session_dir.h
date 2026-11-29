#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/snapshot.h"

namespace democue::compare {

// The inputs of an offline analysis (design.md 8.9), saved as analyze.json in the session log
// directory.
struct AnalyzeInput {
  std::string video;
  bool tts_audio = false;  // narration came from a separate TTS file, not the video's track
  std::int64_t tts_offset_ms = 0;
};

// A finished session log directory (design.md 9.5) as the report reads it.
struct SessionDir {
  std::string session_id;  // the directory name
  Snapshot snapshot;
  std::vector<std::string> script;    // script.txt, one sentence per line; empty without a script
  std::optional<AnalyzeInput> input;  // only when analyze.json exists
  std::int64_t wall_time_ms = 0;      // processing time, summary.json duration_ms
  std::int64_t media_end_ms = 0;
  std::uint64_t dropped_total = 0;  // every drop counter in summary.json; 0 offline (9.7)
  std::int64_t asr_gap_ms = 0;      // audio the ASR skipped
};

// Reads scenes.jsonl, utterances.jsonl and summary.json, and analyze.json and script.txt when they
// exist. Throws std::runtime_error naming the file, and the line for JSONL, on missing or malformed
// input.
SessionDir read_session_dir(const std::filesystem::path& dir);

// The non-blank lines of a script file, one sentence each. Throws std::runtime_error naming the
// file, and the line for invalid UTF-8.
std::vector<std::string> read_script(const std::filesystem::path& file);

// Writes analyze.json and copies `script` to script.txt in `dir`. Throws on a write failure.
void write_analyze_inputs(const std::filesystem::path& dir, const AnalyzeInput& input,
                          const std::optional<std::filesystem::path>& script);

// Removes analyze.json and script.txt from `dir` if they exist, so a run that rewrites the logs
// leaves none of an earlier analysis's inputs behind. Throws on a removal failure.
void remove_analyze_inputs(const std::filesystem::path& dir);

// kThresholds with the fields present in the JSON object in `file` replaced. Throws
// std::runtime_error naming the file for an unknown key, a wrong type or malformed JSON.
Thresholds read_thresholds(const std::filesystem::path& file);

// report.json for `report` of `session` (design.md 8.8, with 8.9 input and processing when the
// session has analyze inputs): the problem items only, or every check too when `include_ok`.
// `thresholds` are the ones `report` was computed with; they are echoed for tuning.
std::string report_json(const SessionDir& session, const Report& report,
                        const Thresholds& thresholds, bool include_ok);

}  // namespace democue::compare
