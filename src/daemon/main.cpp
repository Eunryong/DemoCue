#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/speech.h"
#include "dev_analyze.h"
#include "dev_bench.h"
#include "dev_eval.h"
#include "dev_ocr.h"
#include "dev_p4.h"
#include "dev_run.h"
#include "dev_tag.h"
#include "models.h"
#include "server.h"

namespace {

// democue spawns democued with its own environment, so $DEMOCUE_MODEL_DIR reaches it.
std::filesystem::path default_model_dir() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread starts
  return democue::daemon::default_model_dir(
      std::getenv("DEMOCUE_MODEL_DIR"),
      democue::proto::sibling_executable("democued").parent_path(), DEMOCUE_BUILD_MODEL_DIR);
}

// Shell convention: 1 for runtime errors, 2 for usage errors (design.md 8.1 exit codes).
constexpr int kExitRuntimeError = 1;
constexpr int kExitArgumentError = 2;

// An hour each way: past the longest session the design measures (P4, 30 minutes), while the
// leading silence a positive offset adds (16 kHz float) stays under 250 MB.
constexpr std::int64_t kMaxOffsetMs = 3'600'000;

// design.md 9.4 P4: a 30-minute session.
constexpr int kP4Minutes = 30;

using Flags = std::map<std::string_view, std::string_view>;

struct DevCommand {
  std::string_view name;
  std::string_view usage;
  std::span<const std::string_view> required;
  std::span<const std::string_view> optional;
  std::span<const std::string_view> switches;  // flags without a value; present maps to ""
  bool (*run)(const Flags&);                   // false if a flag value is invalid
};

std::optional<Flags> parse_flags(std::span<const std::string_view> args, const DevCommand& cmd) {
  Flags flags;
  while (!args.empty()) {
    const bool is_switch = std::ranges::find(cmd.switches, args.front()) != cmd.switches.end();
    if (!is_switch && args.size() < 2) {
      return std::nullopt;
    }
    const std::string_view value = is_switch ? std::string_view() : args.subspan(1).front();
    if (!args.front().starts_with("--") || !flags.emplace(args.front(), value).second) {
      return std::nullopt;
    }
    args = args.subspan(is_switch ? 1 : 2);
  }
  const auto known = [&](const auto& entry) {
    return std::ranges::find(cmd.required, entry.first) != cmd.required.end() ||
           std::ranges::find(cmd.optional, entry.first) != cmd.optional.end() ||
           std::ranges::find(cmd.switches, entry.first) != cmd.switches.end();
  };
  const auto present = [&](std::string_view flag) { return flags.contains(flag); };
  if (!args.empty() || !std::ranges::all_of(flags, known) ||
      !std::ranges::all_of(cmd.required, present)) {
    return std::nullopt;
  }
  return flags;
}

std::optional<std::string_view> get(const Flags& flags, std::string_view flag) {
  const auto it = flags.find(flag);
  return it == flags.end() ? std::nullopt : std::optional(it->second);
}

bool run_ocr(const Flags& flags) {
  democue::dev::run_dev_ocr({
      .images = flags.at("--images"),
      .labels = flags.at("--labels"),
      .detector = flags.at("--det"),
      .recognizer = flags.at("--rec"),
      .dictionary = flags.at("--dict"),
      .dump = get(flags, "--dump"),
  });
  return true;
}

// "max" or a finite rate above zero; 1.0 when absent (design.md 5.1). The outer nullopt means
// the text is invalid, the inner one means "max".
std::optional<std::optional<double>> parse_speed(std::optional<std::string_view> text) {
  if (!text) {
    return std::optional(1.0);
  }
  if (*text == "max") {
    return std::optional<double>();
  }
  double speed = 0;
  const char* last = std::to_address(text->end());
  const auto [end, error] = std::from_chars(std::to_address(text->begin()), last, speed);
  if (error != std::errc() || end != last || !std::isfinite(speed) || speed <= 0) {
    return std::nullopt;
  }
  return std::optional(speed);
}

// The narration language as `analyze --lang` takes it (commands.cpp kLangs); Korean when absent.
std::optional<democue::proto::Lang> parse_lang(std::optional<std::string_view> text) {
  if (!text || *text == "ko") {
    return democue::proto::Lang::kKo;
  }
  if (*text == "en") {
    return democue::proto::Lang::kEn;
  }
  return std::nullopt;
}

std::optional<std::int64_t> parse_ms(std::optional<std::string_view> text) {
  if (!text) {
    return 0;
  }
  std::int64_t ms = 0;
  const char* last = std::to_address(text->end());
  const auto [end, error] = std::from_chars(std::to_address(text->begin()), last, ms);
  if (error != std::errc() || end != last || ms < -kMaxOffsetMs || ms > kMaxOffsetMs) {
    return std::nullopt;
  }
  return ms;
}

// A run clears what an earlier run left in its output directory, script.txt included, before it
// starts (remove_run_outputs), so a script kept in that directory could be deleted.
bool inside(const std::filesystem::path& file, const std::filesystem::path& dir) {
  const auto parent =
      std::filesystem::weakly_canonical(std::filesystem::absolute(file)).parent_path();
  return parent == std::filesystem::weakly_canonical(std::filesystem::absolute(dir));
}

bool run_run(const Flags& flags) {
  const auto speed = parse_speed(get(flags, "--speed"));
  const auto model = get(flags, "--model");
  const auto audio = get(flags, "--audio");
  const auto offset = parse_ms(get(flags, "--audio-offset-ms"));
  // The video models (OCR and picture) come together or not at all; without them only the audio
  // path runs, which needs the whisper model. The script is compared with ASR output, which needs
  // the model; so is a separate audio file.
  const auto ocr_flags = std::ranges::count_if(
      std::array<std::string_view, 4>{"--det", "--rec", "--dict", "--picture"},
      [&](std::string_view flag) { return flags.contains(flag); });
  const bool ocr = ocr_flags == 4;
  if (!speed || !offset || (ocr_flags != 0 && !ocr) || (!ocr && !model) ||
      (!model && (flags.contains("--script") || audio)) ||
      (!audio && flags.contains("--audio-offset-ms"))) {
    return false;
  }
  if (const auto script = get(flags, "--script");
      script && inside(*script, flags.at("--log-dir"))) {
    return false;
  }
  std::vector<democue::NarrationIntent> intents;
  if (const auto script = get(flags, "--script")) {
    for (const democue::dev::TimelineEntry& e : democue::dev::read_timeline(*script)) {
      intents.push_back(e.intent);
    }
  }
  democue::dev::run_dev_run({
      .input = flags.at("--input"),
      .audio = audio ? std::optional<std::filesystem::path>(*audio) : std::nullopt,
      .audio_offset_ms = *offset,
      .speed = *speed,
      .log_dir = flags.at("--log-dir"),
      .models = ocr ? std::optional<democue::dev::VideoModels>({
                          .ocr =
                              {
                                  .detector = flags.at("--det"),
                                  .recognizer = flags.at("--rec"),
                                  .dictionary = flags.at("--dict"),
                              },
                          .picture = flags.at("--picture"),
                      })
                    : std::nullopt,
      .model = model ? std::optional<std::filesystem::path>(*model) : std::nullopt,
      .intents = std::move(intents),
  });
  return true;
}

bool run_bench(const Flags& flags) {
  if (flags.contains("--audio") && !flags.contains("--script")) {
    return false;  // the anchors are found per script sentence
  }
  const auto path = [&](std::string_view flag) {
    const auto value = get(flags, flag);
    return value ? std::optional<std::filesystem::path>(*value) : std::nullopt;
  };
  democue::dev::run_dev_bench({
      .log_dir = flags.at("--log-dir"),
      .labels = path("--labels"),
      .script = path("--script"),
      .audio = path("--audio"),
  });
  return true;
}

std::optional<std::filesystem::path> path_of(const Flags& flags, std::string_view flag) {
  const auto value = get(flags, flag);
  return value ? std::optional<std::filesystem::path>(*value) : std::nullopt;
}

bool run_analyze(const Flags& flags) {
  const auto offset = parse_ms(get(flags, "--tts-offset-ms"));
  const auto lang = parse_lang(get(flags, "--lang"));
  if (!offset || !lang || (!flags.contains("--tts-audio") && flags.contains("--tts-offset-ms"))) {
    return false;
  }
  const auto script = path_of(flags, "--script-file");
  if (script && inside(*script, flags.at("--out"))) {
    return false;
  }
  const std::filesystem::path det = flags.at("--det");
  democue::dev::run_dev_analyze(
      {
          .video = flags.at("--video"),
          .tts_audio = path_of(flags, "--tts-audio"),
          .tts_offset_ms = *offset,
          .script_file = script,
          .out = flags.at("--out"),
          .model_dir = std::nullopt,  // dev analyze takes each model file instead
          .lang = *lang,
          .query =
              {
                  .types = {},
                  .min_severity = 0,
                  .include_ok = flags.contains("--include-ok"),
                  .limit = std::numeric_limits<std::int64_t>::max(),
              },
      },
      {
          .dir = det.parent_path(),
          .det = det,
          .rec = flags.at("--rec"),
          .dict = flags.at("--dict"),
          .whisper = flags.at("--model"),
          .picture = flags.at("--picture"),
          .kiwi = flags.at("--kiwi"),
      });
  return true;
}

bool run_report(const Flags& flags) {
  const auto thresholds = path_of(flags, "--thresholds");
  democue::dev::write_report(
      flags.at("--log-dir"),
      thresholds ? democue::compare::read_thresholds(*thresholds) : democue::compare::kThresholds,
      flags.contains("--include-ok"));
  return true;
}

bool run_tag(const Flags& flags) {
  democue::dev::run_dev_tag(flags.at("--log-dir"), flags.at("--kiwi"));
  return true;
}

bool run_p4(const Flags& flags) {
  int minutes = kP4Minutes;
  if (const auto text = get(flags, "--minutes")) {
    const char* last = std::to_address(text->end());
    const auto [end, error] = std::from_chars(std::to_address(text->begin()), last, minutes);
    if (error != std::errc() || end != last || minutes <= 0) {
      return false;
    }
  }
  democue::dev::run_dev_p4({
      .video = flags.at("--video"),
      .audio_kind = std::string(get(flags, "--audio-kind").value_or("from_video")),
      .audio = path_of(flags, "--audio"),
      .minutes = minutes,
      .out = flags.at("--out"),
      .democue = path_of(flags, "--democue"),
  });
  return true;
}

bool run_eval(const Flags& flags) {
  democue::dev::run_dev_eval(flags.at("--runs"));
  return true;
}

constexpr std::array<std::string_view, 5> kOcrRequired{
    "--images", "--labels", "--det", "--rec", "--dict",
};
constexpr std::array<std::string_view, 1> kOcrOptional{"--dump"};
constexpr std::array<std::string_view, 2> kRunRequired{"--input", "--log-dir"};
constexpr std::array<std::string_view, 9> kRunOptional{
    "--det",   "--rec",    "--dict",  "--picture",         "--speed",
    "--model", "--script", "--audio", "--audio-offset-ms",
};
constexpr std::array<std::string_view, 1> kBenchRequired{"--log-dir"};
constexpr std::array<std::string_view, 3> kBenchOptional{"--labels", "--script", "--audio"};
constexpr std::array<std::string_view, 1> kEvalRequired{"--runs"};
constexpr std::array<std::string_view, 8> kAnalyzeRequired{
    "--video", "--out", "--det", "--rec", "--dict", "--picture", "--model", "--kiwi",
};
constexpr std::array<std::string_view, 4> kAnalyzeOptional{
    "--tts-audio",
    "--tts-offset-ms",
    "--script-file",
    "--lang",
};
constexpr std::array<std::string_view, 1> kReportRequired{"--log-dir"};
constexpr std::array<std::string_view, 1> kReportOptional{"--thresholds"};
constexpr std::array<std::string_view, 1> kIncludeOk{"--include-ok"};
constexpr std::array<std::string_view, 2> kTagRequired{"--log-dir", "--kiwi"};
constexpr std::array<std::string_view, 2> kP4Required{"--video", "--out"};
constexpr std::array<std::string_view, 4> kP4Optional{
    "--audio-kind",
    "--audio",
    "--minutes",
    "--democue",
};

constexpr std::array<DevCommand, 8> kCommands{{
    {
        .name = "ocr",
        .usage = "democued dev ocr --images <dir> --labels <dir> --det <onnx> --rec <onnx> "
                 "--dict <txt> [--dump <dir>]",
        .required = kOcrRequired,
        .optional = kOcrOptional,
        .switches = {},
        .run = run_ocr,
    },
    {
        .name = "run",
        .usage = "democued dev run --input <media> [--speed <rate>|max] --log-dir <dir> "
                 "[--det <onnx> --rec <onnx> --dict <txt> --picture <onnx>] [--model <ggml.bin> "
                 "[--script "
                 "<timeline.json>] [--audio <media> [--audio-offset-ms <ms>]]] (OCR models, "
                 "whisper model or both)",
        .required = kRunRequired,
        .optional = kRunOptional,
        .switches = {},
        .run = run_run,
    },
    {
        .name = "bench",
        .usage = "democued dev bench --log-dir <dir> [--labels <json>] "
                 "[--script <timeline.json> [--audio <media>]]",
        .required = kBenchRequired,
        .optional = kBenchOptional,
        .switches = {},
        .run = run_bench,
    },
    {
        .name = "eval",
        .usage = "democued dev eval --runs <tsv of labels.json<TAB>report.json>",
        .required = kEvalRequired,
        .optional = {},
        .switches = {},
        .run = run_eval,
    },
    {
        .name = "analyze",
        .usage =
            "democued dev analyze --video <media> [--tts-audio <media> [--tts-offset-ms <ms>]] "
            "[--script-file <txt>] --out <dir> --det <onnx> --rec <onnx> --dict <txt> --picture "
            "<onnx> --model <ggml.bin> --kiwi <dir> [--lang ko|en] [--include-ok]",
        .required = kAnalyzeRequired,
        .optional = kAnalyzeOptional,
        .switches = kIncludeOk,
        .run = run_analyze,
    },
    {
        .name = "report",
        .usage = "democued dev report --log-dir <dir> [--thresholds <json>] [--include-ok]",
        .required = kReportRequired,
        .optional = kReportOptional,
        .switches = kIncludeOk,
        .run = run_report,
    },
    {
        .name = "tag",
        .usage = "democued dev tag --log-dir <dir> --kiwi <dir> (re-tags utterances.jsonl in "
                 "place)",
        .required = kTagRequired,
        .optional = {},
        .switches = {},
        .run = run_tag,
    },
    {
        .name = "p4",
        .usage = "democued dev p4 --video <media> [--audio-kind from_video|file [--audio <media>]] "
                 "[--minutes <n>] --out <dir> [--democue <path>]",
        .required = kP4Required,
        .optional = kP4Optional,
        .switches = {},
        .run = run_p4,
    },
}};  // NOLINT(readability-trailing-comma): the outer braces are std::array's own aggregate

int usage_error() {
  std::cerr << "usage:\n";
  for (const DevCommand& cmd : kCommands) {
    std::cerr << "  " << cmd.usage << '\n';
  }
  return kExitArgumentError;
}

}  // namespace

// `serve` is the agent commands' daemon, which democue spawns. Dev commands are for people, not
// agents: plain-text output, no JSON envelope (CONTRIBUTING.md 4 covers agent commands).
int main(int argc, char** argv) {
  // One boundary for files, models and OpenCV: any failure ends the run with exit 1.
  try {
    const auto raw = std::span(argv, static_cast<std::size_t>(argc));
    const std::vector<std::string_view> args(raw.begin(), raw.end());
    const auto command = std::span(args).subspan(std::min<std::size_t>(args.size(), 1));
    if (!command.empty() && command.front() == "serve") {
      return democue::daemon::run_serve(command.subspan(1),
                                        democue::daemon::model_files(default_model_dir()),
                                        democue::daemon::load_models);
    }
    if (command.size() < 2 || command.front() != "dev") {
      return usage_error();
    }
    const auto* cmd = std::ranges::find(kCommands, command.subspan(1).front(), &DevCommand::name);
    if (cmd == kCommands.end()) {
      return usage_error();
    }
    const auto flags = parse_flags(command.subspan(2), *cmd);
    if (!flags || !cmd->run(*flags)) {
      return usage_error();
    }
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "democued: " << e.what() << '\n';
    return kExitRuntimeError;
  }
}
