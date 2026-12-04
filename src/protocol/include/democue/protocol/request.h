#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <regex>
#include <string>
#include <variant>
#include <vector>

#include "democue/protocol/commands.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/time.h"
#include "democue/shared/report_names.h"

namespace democue::proto {

// Each enum lists its flag's values in table order.
enum class AudioKind : std::uint8_t { kFile, kFromVideo };
// The narration's language, which whisper is run in; ordered like commands.cpp kLangs.
enum class Lang : std::uint8_t { kKo, kEn };
enum class MatchMode : std::uint8_t { kContains, kExact, kRegex, kFuzzy };

struct TextAppears {
  std::string text;
  MatchMode match = MatchMode::kFuzzy;
  double min_similarity = 0;
  std::optional<BBox> region;
  std::optional<std::regex> pattern;  // compiled `text` when match is kRegex
};
struct TextDisappears {
  std::string text;
  std::optional<BBox> region;
};
struct SceneChange {
  std::optional<std::int64_t> after_scene;  // nullopt: the scene current at the call
};
struct RegionChange {
  BBox region;
  double min_area_ratio;
};
struct Stable {
  std::int64_t for_ms;
  bool require_ocr;
};
using Condition = std::variant<TextAppears, TextDisappears, SceneChange, RegionChange, Stable>;

struct ReportQuery {
  std::vector<ItemType> types;  // empty: every type
  double min_severity;
  bool include_ok;
  std::int64_t limit;
};

struct StartArgs {
  std::filesystem::path video;
  double speed = 1;
  AudioKind audio_kind = AudioKind::kFile;
  std::optional<std::filesystem::path> audio;  // given exactly when audio_kind is kFile
  std::int64_t audio_offset_ms = 0;
  std::optional<std::filesystem::path> script_file;
  std::filesystem::path out;
  std::optional<std::filesystem::path> model_dir;  // nullopt: the daemon's default
  Lang lang = Lang::kKo;
};
struct StopArgs {
  std::int64_t drain_timeout_ms;
};
struct ObserveArgs {
  std::optional<TimeArg> at;  // nullopt: now
  bool include_subtitles;
  double min_confidence;
  std::int64_t max_blocks;
};
struct CheckArgs {
  std::string text;
  TimeArg start;
  std::optional<TimeArg> end;  // nullopt: still speaking
  Hint hint;
  std::int64_t wait_final_ms;
};
struct WaitChangeArgs {
  Condition condition;
  std::int64_t timeout_ms;
};
struct WaitSpeechEndArgs {
  std::int64_t timeout_ms;
  bool require_final;
};
struct ReportArgs {
  ReportQuery query;
  std::optional<std::string> cursor;
  std::filesystem::path out;  // the log root whose session list names the session
};
struct AnalyzeArgs {
  std::filesystem::path video;
  std::optional<std::filesystem::path> tts_audio;
  std::int64_t tts_offset_ms;
  std::optional<std::filesystem::path> script_file;
  std::filesystem::path out;
  std::optional<std::filesystem::path> model_dir;  // nullopt: the daemon's default
  Lang lang = Lang::kKo;
  ReportQuery query;
};
// Indexed like Command.
using Args = std::variant<StartArgs, StopArgs, ObserveArgs, CheckArgs, WaitChangeArgs,
                          WaitSpeechEndArgs, ReportArgs, AnalyzeArgs>;

struct Request {
  Command command;
  std::optional<std::string> session;
  Args args;
};

// The one validator: kinds, ranges, exactly-one groups and only-with rules. The CLI calls it
// before it connects, the daemon on every request line.
std::variant<Request, Error> parse_request(const RawRequest& raw);

}  // namespace democue::proto
