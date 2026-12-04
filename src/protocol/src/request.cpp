#include "democue/protocol/request.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "democue/protocol/commands.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/time.h"
#include "democue/shared/report_names.h"
#include "values.h"

namespace democue::proto {

namespace {

using sv = std::string_view;
namespace fs = std::filesystem;

template <class T>
T get(const Values& values, sv name) {
  return std::get<T>(values.at(name));
}

template <class T>
std::optional<T> maybe(const Values& values, sv name) {
  const auto it = values.find(name);
  return it == values.end() ? std::nullopt : std::optional<T>(std::get<T>(it->second));
}

template <class E>
E choice(const Values& values, sv name) {
  return static_cast<E>(get<Choice>(values, name).index);
}

bool on(const Values& values, sv name) { return values.contains(name); }

ReportQuery report_query(const Values& values) {
  std::vector<ItemType> types;
  for (const Choice c : maybe<std::vector<Choice>>(values, "types").value_or({})) {
    types.push_back(static_cast<ItemType>(c.index));
  }
  return {
      .types = std::move(types),
      .min_severity = get<double>(values, "min-severity"),
      .include_ok = on(values, "include-ok"),
      .limit = get<std::int64_t>(values, "limit"),
  };
}

std::variant<Condition, Error> text_appears(const CommandSpec& spec, const Values& values) {
  TextAppears out{
      .text = get<std::string>(values, "text-appears"),
      .match = choice<MatchMode>(values, "match"),
      .min_similarity = get<double>(values, "min-similarity"),
      .region = maybe<BBox>(values, "region"),
      .pattern = std::nullopt,
  };
  try {
    if (out.match == MatchMode::kRegex) {
      out.pattern.emplace(out.text);
    }
  } catch (const std::regex_error& e) {
    return invalid(spec, *find_flag(spec, "text-appears"),
                   std::string("not a valid regex: ") + e.what());
  }
  return out;
}

std::variant<Condition, Error> condition(const CommandSpec& spec, const Values& values) {
  if (on(values, "text-appears")) {
    return text_appears(spec, values);
  }
  if (auto text = maybe<std::string>(values, "text-disappears")) {
    return TextDisappears{.text = *std::move(text), .region = maybe<BBox>(values, "region")};
  }
  if (on(values, "scene-change")) {
    return SceneChange{.after_scene = maybe<std::int64_t>(values, "after-scene")};
  }
  if (auto region = maybe<BBox>(values, "region-change")) {
    return RegionChange{.region = *region, .min_area_ratio = get<double>(values, "min-area-ratio")};
  }
  return Stable{
      .for_ms = get<std::int64_t>(values, "for-ms"),
      .require_ocr = !on(values, "no-require-ocr"),
  };
}

std::variant<Args, Error> check_args(const CommandSpec& spec, const Values& values) {
  if (!on(values, "text")) {
    return invalid(spec, *find_flag(spec, "text-file"), "is read by the CLI and sent as --text");
  }
  return CheckArgs{
      .text = get<std::string>(values, "text"),
      .start = get<TimeArg>(values, "start"),
      .end = maybe<TimeArg>(values, "end"),
      .hint = choice<Hint>(values, "hint"),
      .wait_final_ms = get<std::int64_t>(values, "wait-final-ms"),
  };
}

std::variant<Args, Error> wait_change_args(const CommandSpec& spec, const Values& values) {
  auto chosen = condition(spec, values);
  if (auto* error = std::get_if<Error>(&chosen)) {
    return std::move(*error);
  }
  return WaitChangeArgs{
      .condition = std::get<Condition>(std::move(chosen)),
      .timeout_ms = get<std::int64_t>(values, "timeout-ms"),
  };
}

StartArgs start_args(const Values& values) {
  return {
      .video = get<fs::path>(values, "video"),
      .speed = get<double>(values, "speed"),
      .audio_kind = choice<AudioKind>(values, "audio-kind"),
      .audio = maybe<fs::path>(values, "audio"),
      .audio_offset_ms = get<std::int64_t>(values, "audio-offset-ms"),
      .script_file = maybe<fs::path>(values, "script-file"),
      .out = get<fs::path>(values, "out"),
      .model_dir = maybe<fs::path>(values, "model-dir"),
      .lang = choice<Lang>(values, "lang"),
  };
}

AnalyzeArgs analyze_args(const Values& values) {
  return {
      .video = get<fs::path>(values, "video"),
      .tts_audio = maybe<fs::path>(values, "tts-audio"),
      .tts_offset_ms = maybe<std::int64_t>(values, "tts-offset-ms").value_or(0),
      .script_file = maybe<fs::path>(values, "script-file"),
      .out = get<fs::path>(values, "out"),
      .model_dir = maybe<fs::path>(values, "model-dir"),
      .lang = choice<Lang>(values, "lang"),
      .query = report_query(values),
  };
}

std::variant<Args, Error> args_of(const CommandSpec& spec, const Values& values) {
  switch (spec.command) {
    case Command::kStart:
      return start_args(values);
    case Command::kStop:
      return StopArgs{.drain_timeout_ms = get<std::int64_t>(values, "drain-timeout-ms")};
    case Command::kObserve:
      return ObserveArgs{
          .at = maybe<TimeArg>(values, "at"),
          .include_subtitles = on(values, "include-subtitles"),
          .min_confidence = get<double>(values, "min-confidence"),
          .max_blocks = get<std::int64_t>(values, "max-blocks"),
      };
    case Command::kCheck:
      return check_args(spec, values);
    case Command::kWaitChange:
      return wait_change_args(spec, values);
    case Command::kWaitSpeechEnd:
      return WaitSpeechEndArgs{
          .timeout_ms = get<std::int64_t>(values, "timeout-ms"),
          .require_final = !on(values, "no-require-final"),
      };
    case Command::kReport:
      return ReportArgs{
          .query = report_query(values),
          .cursor = maybe<std::string>(values, "cursor"),
          .out = get<fs::path>(values, "out"),
      };
    case Command::kAnalyze:
      return analyze_args(values);
  }
  return {};
}

}  // namespace

std::variant<Request, Error> parse_request(const RawRequest& raw) {
  auto values = values_of(raw);
  if (auto* error = std::get_if<Error>(&values)) {
    return std::move(*error);
  }
  auto args =
      args_of(kCommands.at(static_cast<std::size_t>(raw.command)), std::get<Values>(values));
  if (auto* error = std::get_if<Error>(&args)) {
    return std::move(*error);
  }
  return Request{
      .command = raw.command,
      .session = raw.session,
      .args = std::get<Args>(std::move(args)),
  };
}

}  // namespace democue::proto
