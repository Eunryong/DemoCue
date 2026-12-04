#include "democue/protocol/commands.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "democue/protocol/errors.h"
#include "democue/shared/report_names.h"
#include "democue/shared/wire_name.h"

namespace democue::proto {

namespace {

using sv = std::string_view;
using enum Kind;

// Stage 6 plays files only: live capture and loopback audio are stage 7 (daemon-cli-stage6.md).
constexpr std::array<sv, 1> kVideoKinds{"file"};
constexpr std::array<sv, 2> kAudioKinds{"file", "from_video"};
constexpr std::array<sv, 2> kLangs{"ko", "en"};    // request.h Lang, as whisper names them
constexpr std::array<sv, 1> kProfiles{"default"};  // until profiles exist (daemon-cli-stage6.md)
constexpr std::array<sv, 4> kMatches{"contains", "exact", "regex", "fuzzy"};

// Flag::with conditions.
constexpr std::array<sv, 1> kOnAudioFile{"audio-kind=file"};
constexpr std::array<sv, 1> kOnAppears{"text-appears"};
constexpr std::array<sv, 2> kOnText{"text-appears", "text-disappears"};
constexpr std::array<sv, 1> kOnScene{"scene-change"};
constexpr std::array<sv, 1> kOnRegion{"region-change"};
constexpr std::array<sv, 1> kOnStable{"stable"};
constexpr std::array<sv, 1> kOnTts{"tts-audio"};

// Offsets reach an hour each way: past the longest session the design measures (P4, 30 min).
constexpr double kHourMs = 3'600'000;
// design.md 8.6: waits end within 60 s so the agent's shell timeout does not kill the CLI (R-9).
constexpr double kMaxWaitMs = 60'000;
constexpr double kChars = 2'000;  // design.md 8.5, the longest text any flag takes
constexpr double kMaxInt =        // no scene id gets near it
    static_cast<double>(std::numeric_limits<std::int32_t>::max());

template <std::size_t N, std::size_t M>
constexpr std::array<Flag, N + M> concat(const std::array<Flag, N>& a,
                                         const std::array<Flag, M>& b) {
  std::array<Flag, N + M> out{};
  std::ranges::copy(a, out.begin());
  std::ranges::copy(b, std::next(out.begin(), N));
  return out;
}

// design.md 8.2
constexpr std::array kStart{
    Flag{.name = "video-kind", .kind = kEnum, .values = kVideoKinds, .required = true},
    Flag{.name = "video", .kind = kPath, .required = true},
    Flag{.name = "speed", .kind = kNumber, .min = 0.1, .max = 8, .fallback = "1"},
    Flag{.name = "audio-kind", .kind = kEnum, .values = kAudioKinds, .required = true},
    Flag{.name = "audio", .kind = kPath, .required = true, .with = kOnAudioFile},
    Flag{.name = "audio-offset-ms", .kind = kInt, .min = -kHourMs, .max = kHourMs, .fallback = "0"},
    Flag{.name = "script-file", .kind = kPath},
    Flag{.name = "out", .kind = kPath, .fallback = "./sessions"},
    Flag{.name = "profile", .kind = kEnum, .values = kProfiles, .fallback = "default"},
    Flag{.name = "model-dir", .kind = kPath},
    Flag{.name = "lang", .kind = kEnum, .values = kLangs, .fallback = "ko"},
};

// design.md 8.3
constexpr std::array kStop{
    Flag{.name = "drain-timeout-ms", .kind = kInt, .max = 30'000, .fallback = "5000"},
};

// design.md 8.4
constexpr std::array kObserve{
    Flag{.name = "at", .kind = kTime},
    Flag{.name = "include-subtitles", .kind = kSwitch},
    Flag{.name = "min-confidence", .kind = kNumber, .max = 1, .fallback = "0"},
    Flag{.name = "max-blocks", .kind = kInt, .min = 1, .max = 500, .fallback = "200"},
};

// design.md 8.5
constexpr std::array kCheck{
    Flag{.name = "text", .kind = kString, .min = 1, .max = kChars, .group = "text"},
    Flag{.name = "text-file", .kind = kPath, .group = "text"},
    Flag{.name = "start", .kind = kTime, .required = true},
    Flag{.name = "end", .kind = kTime},
    Flag{
        .name = "hint",
        .kind = kEnum,
        .values = WireNames<Hint>::kNames,
        .fallback = wire_name(Hint::kAuto),
    },
    Flag{.name = "wait-final-ms", .kind = kInt, .max = 10'000, .fallback = "0"},
};

// design.md 8.6
constexpr std::array kWaitChange{
    Flag{.name = "timeout-ms", .kind = kInt, .max = kMaxWaitMs, .required = true},
    Flag{.name = "text-appears", .kind = kString, .min = 1, .max = kChars, .group = "condition"},
    Flag{.name = "text-disappears", .kind = kString, .min = 1, .max = kChars, .group = "condition"},
    Flag{.name = "scene-change", .kind = kSwitch, .group = "condition"},
    Flag{.name = "region-change", .kind = kBBox, .group = "condition"},
    Flag{.name = "stable", .kind = kSwitch, .group = "condition"},
    Flag{
        .name = "match",
        .kind = kEnum,
        .values = kMatches,
        .fallback = "fuzzy",
        .with = kOnAppears,
    },
    Flag{
        .name = "min-similarity",
        .kind = kNumber,
        .max = 1,
        .fallback = "0.85",
        .with = kOnAppears,
    },
    Flag{.name = "region", .kind = kBBox, .with = kOnText},
    Flag{.name = "after-scene", .kind = kInt, .max = kMaxInt, .with = kOnScene},
    Flag{.name = "min-area-ratio", .kind = kNumber, .max = 1, .fallback = "0.1", .with = kOnRegion},
    Flag{.name = "for-ms", .kind = kInt, .max = kMaxWaitMs, .fallback = "500", .with = kOnStable},
    Flag{.name = "no-require-ocr", .kind = kSwitch, .with = kOnStable},
};

// design.md 8.7
constexpr std::array kWaitSpeechEnd{
    Flag{.name = "timeout-ms", .kind = kInt, .max = kMaxWaitMs, .required = true},
    Flag{.name = "no-require-final", .kind = kSwitch},
};

// design.md 8.8; analyze takes the same filters (8.9).
constexpr std::array kReportFilters{
    Flag{.name = "types", .kind = kList, .values = WireNames<ItemType>::kNames},
    Flag{.name = "min-severity", .kind = kNumber, .max = 1, .fallback = "0"},
    Flag{.name = "include-ok", .kind = kSwitch},
    Flag{.name = "limit", .kind = kInt, .min = 1, .max = 1'000, .fallback = "200"},
};
constexpr auto kReport =
    concat(kReportFilters, std::array{
                               Flag{.name = "cursor", .kind = kString, .min = 1, .max = kChars},
                               Flag{.name = "out", .kind = kPath, .fallback = "./sessions"},
                           });

// design.md 8.9
constexpr auto kAnalyze = concat(
    std::array{
        Flag{.name = "video", .kind = kPath, .required = true},
        Flag{.name = "tts-audio", .kind = kPath},
        Flag{
            .name = "tts-offset-ms",
            .kind = kInt,
            .min = -kHourMs,
            .max = kHourMs,
            .fallback = "0",
            .with = kOnTts,
        },
        Flag{.name = "script-file", .kind = kPath},
        Flag{.name = "out", .kind = kPath, .fallback = "./sessions"},
        Flag{.name = "profile", .kind = kEnum, .values = kProfiles, .fallback = "default"},
        Flag{.name = "model-dir", .kind = kPath},
        Flag{.name = "lang", .kind = kEnum, .values = kLangs, .fallback = "ko"},
    },
    kReportFilters);

// design.md 8.1: every command takes it. Longer than any id start writes.
constexpr Flag kSessionFlag{.name = "session", .kind = Kind::kString, .min = 1, .max = 128};

// The reply margins: model loading and warm-up for start, local socket round trip otherwise.
constexpr std::int64_t kStartReplyMs = 120'000;
constexpr std::int64_t kStopMarginMs = 10'000;
constexpr std::int64_t kReplyMarginMs = 5'000;

}  // namespace

// NOLINTBEGIN(modernize-use-designated-initializers): the rows read as a table
constexpr std::array<CommandSpec, 8> kCommands{
    {
        {Command::kStart, "start", kStart, kStartReplyMs, ""},
        {Command::kStop, "stop", kStop, kStopMarginMs, "drain-timeout-ms"},
        {Command::kObserve, "observe", kObserve, kReplyMarginMs, ""},
        {Command::kCheck, "check", kCheck, kReplyMarginMs, "wait-final-ms"},
        {Command::kWaitChange, "wait-change", kWaitChange, kReplyMarginMs, "timeout-ms"},
        {Command::kWaitSpeechEnd, "wait-speech-end", kWaitSpeechEnd, kReplyMarginMs, "timeout-ms"},
        {Command::kReport, "report", kReport, std::nullopt, ""},
        {Command::kAnalyze, "analyze", kAnalyze, std::nullopt, ""},
    },
};
// NOLINTEND(modernize-use-designated-initializers)
static_assert(std::ranges::all_of(kCommands, [](const CommandSpec& c) {
  return &c - kCommands.data() == static_cast<std::ptrdiff_t>(c.command);
}));

namespace {

using json = nlohmann::ordered_json;

std::string join(std::span<const sv> values, sv separator) {
  std::string out;
  for (const sv value : values) {
    out.append(out.empty() ? "" : separator).append(value);
  }
  return out;
}

// Indexed by Kind; enum and list values are spelled out instead.
constexpr std::array<sv, 9> kPlaceholders{
    " <text>", " <path>", " <int>", " <number>", " <time>", " <x,y,w,h>", "", "", "",
};

std::string placeholder(const Flag& flag) {
  if (flag.kind == Kind::kEnum) {
    return " <" + join(flag.values, "|") + ">";
  }
  if (flag.kind == Kind::kList) {
    return " <" + join(flag.values, ",") + ",...>";
  }
  return std::string(kPlaceholders.at(static_cast<std::size_t>(flag.kind)));
}

std::string term(const Flag& flag) { return "--" + std::string(flag.name) + placeholder(flag); }

std::string group_usage(const CommandSpec& spec, sv group) {
  std::string out;
  for (const Flag& flag : spec.flags) {
    if (flag.group == group) {
      out += (out.empty() ? "(" : " | ") + term(flag);
    }
  }
  return out + ")";
}

constexpr sv kNoCommandUsage =
    "democue <start|stop|observe|check|wait-change|wait-speech-end|report|analyze> [flags]";

Error argv_error(const CommandSpec* spec, const std::string& message, json details) {
  details.emplace("usage", spec != nullptr ? usage(*spec) : std::string(kNoCommandUsage));
  return {.code = ErrorCode::kInvalidArgument, .message = message, .details = std::move(details)};
}

}  // namespace

const Flag* find_flag(const CommandSpec& spec, std::string_view name) {
  if (name == kSessionFlag.name) {
    return &kSessionFlag;
  }
  const auto it = std::ranges::find(spec.flags, name, &Flag::name);
  return it == spec.flags.end() ? nullptr : &*it;
}

std::string request_line(const RawRequest& raw) {
  const CommandSpec& spec = kCommands.at(static_cast<std::size_t>(raw.command));
  json args = json::object();
  for (const auto& [name, value] : raw.flags) {
    const Flag* flag = find_flag(spec, name);
    args.emplace(name, flag != nullptr && flag->kind == kSwitch ? json(true) : json(value));
  }
  const json line{
      {"cmd", spec.name},
      {"args", std::move(args)},
      {"session", raw.session ? json(*raw.session) : json(nullptr)},
  };
  return line.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::variant<RawRequest, Error> read_request_line(std::string_view line) {
  const json request = json::parse(line, nullptr, false);
  const auto bad = [](const std::string& message) {
    return Error{.code = ErrorCode::kInvalidArgument, .message = "request line: " + message};
  };
  if (!request.is_object() || !request.contains("cmd") || !request.at("cmd").is_string() ||
      (request.contains("args") && !request.at("args").is_object())) {
    return bad(R"(not {"cmd":<command>,"args":{...},"session":<id>|null})");
  }
  const auto* spec = std::ranges::find(kCommands, request.at("cmd").get<sv>(), &CommandSpec::name);
  if (spec == kCommands.end()) {
    return bad("unknown command " + request.at("cmd").get<std::string>());
  }
  RawRequest raw{.command = spec->command, .session = std::nullopt, .flags = {}};
  if (const json session = request.value("session", json()); session.is_string()) {
    raw.session = session.get<std::string>();
  } else if (!session.is_null()) {
    return bad("session is not a string or null");
  }
  const json args = request.value("args", json::object());
  for (const auto& [name, value] : args.items()) {
    if (!value.is_string() && value != true) {
      return bad("--" + name + " is not a string or true");
    }
    raw.flags.emplace(name, value.is_string() ? value.get<std::string>() : "true");
  }
  return raw;
}

std::optional<std::chrono::milliseconds> reply_timeout(const RawRequest& raw) {
  const CommandSpec& spec = kCommands.at(static_cast<std::size_t>(raw.command));
  if (!spec.reply_ms) {
    return std::nullopt;
  }
  std::int64_t extra = 0;
  if (!spec.reply_flag.empty()) {
    const auto given = raw.flags.find(spec.reply_flag);
    const std::optional<sv> value = given != raw.flags.end()
                                        ? std::optional<sv>(given->second)
                                        : find_flag(spec, spec.reply_flag)->fallback;
    if (value) {
      std::from_chars(std::to_address(value->begin()), std::to_address(value->end()), extra);
    }
  }
  return std::chrono::milliseconds{*spec.reply_ms + extra};
}

std::string usage(const CommandSpec& spec) {
  std::string out = "democue " + std::string(spec.name);
  for (const Flag& flag : spec.flags) {
    const bool group_start =
        !flag.group.empty() && &*std::ranges::find(spec.flags, flag.group, &Flag::group) == &flag;
    if (group_start) {
      out += " " + group_usage(spec, flag.group);
    } else if (flag.group.empty()) {
      out += flag.required && flag.with.empty() ? " " + term(flag) : " [" + term(flag) + "]";
    }
  }
  return out + " [" + term(kSessionFlag) + "]";
}

std::variant<RawRequest, Error> read_argv(std::span<const std::string_view> argv) {
  const auto args = argv.subspan(1);
  const auto* spec = args.empty() ? kCommands.end()
                                  : std::ranges::find(kCommands, args.front(), &CommandSpec::name);
  if (spec == kCommands.end()) {
    const json given = args.empty() ? json(nullptr) : json(args.front());
    return argv_error(nullptr, "unknown command", {{"command", given}});
  }
  RawRequest raw{.command = spec->command, .session = std::nullopt, .flags = {}};
  for (auto rest = args.subspan(1); !rest.empty();) {
    const sv token = rest.front();
    rest = rest.subspan(1);
    const Flag* flag = token.starts_with("--") ? find_flag(*spec, token.substr(2)) : nullptr;
    if (flag == nullptr) {
      return argv_error(spec, "unknown flag or stray value", {{"flag", token}});
    }
    if (flag->kind != Kind::kSwitch && rest.empty()) {
      return argv_error(spec, "flag needs a value", {{"flag", token}});
    }
    const std::string value = flag->kind == Kind::kSwitch ? "true" : std::string(rest.front());
    rest = rest.subspan(flag->kind == Kind::kSwitch ? 0 : 1);
    const bool fresh = flag == &kSessionFlag ? !std::exchange(raw.session, value).has_value()
                                             : raw.flags.emplace(flag->name, value).second;
    if (!fresh) {
      return argv_error(spec, "flag given twice", {{"flag", token}});
    }
  }
  return raw;
}

}  // namespace democue::proto
