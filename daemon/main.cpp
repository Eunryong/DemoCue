#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "democue/speech.h"
#include "dev_bench.h"
#include "dev_eval.h"
#include "dev_ocr.h"
#include "dev_run.h"

namespace {

// Shell convention: 1 for runtime errors, 2 for usage errors (design.md 8.1 exit codes).
constexpr int kExitRuntimeError = 1;
constexpr int kExitArgumentError = 2;

using Flags = std::map<std::string_view, std::string_view>;

struct DevCommand {
  std::string_view name;
  std::string_view usage;
  std::span<const std::string_view> required;
  std::span<const std::string_view> optional;
  bool (*run)(const Flags&);  // false if a flag value is invalid
};

std::optional<Flags> parse_flags(std::span<const std::string_view> args, const DevCommand& cmd) {
  Flags flags;
  for (; args.size() >= 2; args = args.subspan(2)) {
    if (!args.front().starts_with("--") ||
        !flags.emplace(args.front(), args.subspan(1).front()).second) {
      return std::nullopt;
    }
  }
  const auto known = [&](const auto& entry) {
    return std::ranges::find(cmd.required, entry.first) != cmd.required.end() ||
           std::ranges::find(cmd.optional, entry.first) != cmd.optional.end();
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

std::optional<std::int64_t> parse_ms(std::optional<std::string_view> text) {
  if (!text) {
    return 0;
  }
  std::int64_t ms = 0;
  const char* last = std::to_address(text->end());
  const auto [end, error] = std::from_chars(std::to_address(text->begin()), last, ms);
  if (error != std::errc() || end != last) {
    return std::nullopt;
  }
  return ms;
}

bool run_run(const Flags& flags) {
  const auto speed = parse_speed(get(flags, "--speed"));
  const auto model = get(flags, "--model");
  const auto audio = get(flags, "--audio");
  const auto offset = parse_ms(get(flags, "--audio-offset-ms"));
  // The script is compared with ASR output, which needs the model; so is a separate audio file.
  if (!speed || !offset || (!model && (flags.contains("--script") || audio)) ||
      (!audio && flags.contains("--audio-offset-ms"))) {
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
      .models =
          {
              .detector = flags.at("--det"),
              .recognizer = flags.at("--rec"),
              .dictionary = flags.at("--dict"),
          },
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

bool run_eval(const Flags& flags) {
  democue::dev::run_dev_eval(flags.at("--runs"));
  return true;
}

constexpr std::array<std::string_view, 5> kOcrRequired{
    "--images", "--labels", "--det", "--rec", "--dict",
};
constexpr std::array<std::string_view, 1> kOcrOptional{"--dump"};
constexpr std::array<std::string_view, 5> kRunRequired{
    "--input", "--log-dir", "--det", "--rec", "--dict",
};
constexpr std::array<std::string_view, 5> kRunOptional{
    "--speed", "--model", "--script", "--audio", "--audio-offset-ms",
};
constexpr std::array<std::string_view, 1> kBenchRequired{"--log-dir"};
constexpr std::array<std::string_view, 3> kBenchOptional{"--labels", "--script", "--audio"};
constexpr std::array<std::string_view, 1> kEvalRequired{"--runs"};

constexpr std::array<DevCommand, 4> kCommands{{
    {
        .name = "ocr",
        .usage = "democued dev ocr --images <dir> --labels <dir> --det <onnx> --rec <onnx> "
                 "--dict <txt> [--dump <dir>]",
        .required = kOcrRequired,
        .optional = kOcrOptional,
        .run = run_ocr,
    },
    {
        .name = "run",
        .usage = "democued dev run --input <media> [--speed <rate>|max] --log-dir <dir> "
                 "--det <onnx> --rec <onnx> --dict <txt> [--model <ggml.bin> [--script "
                 "<timeline.json>] [--audio <media> [--audio-offset-ms <ms>]]]",
        .required = kRunRequired,
        .optional = kRunOptional,
        .run = run_run,
    },
    {
        .name = "bench",
        .usage = "democued dev bench --log-dir <dir> [--labels <json>] "
                 "[--script <timeline.json> [--audio <media>]]",
        .required = kBenchRequired,
        .optional = kBenchOptional,
        .run = run_bench,
    },
    {
        .name = "eval",
        .usage = "democued dev eval --runs <tsv of labels.json<TAB>report.json>",
        .required = kEvalRequired,
        .optional = {},
        .run = run_eval,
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

// Dev commands are for people, not agents: plain-text output, no JSON envelope (CONTRIBUTING.md 4
// covers agent commands).
int main(int argc, char** argv) {
  // One boundary for files, models and OpenCV: any failure ends the run with exit 1.
  try {
    const auto raw = std::span(argv, static_cast<std::size_t>(argc));
    const std::vector<std::string_view> args(raw.begin(), raw.end());
    const auto command = std::span(args).subspan(std::min<std::size_t>(args.size(), 1));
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
