#include "values.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "democue/protocol/commands.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/time.h"

namespace democue::proto {

namespace {

using sv = std::string_view;
using json = nlohmann::ordered_json;
namespace fs = std::filesystem;

template <class T>
std::optional<T> parse_number(sv text) {
  T value{};
  const char* end = std::to_address(text.end());
  const auto [ptr, ec] = std::from_chars(std::to_address(text.begin()), end, value);
  if (ec != std::errc{} || ptr != end || text.empty() || text.front() == '+') {
    return std::nullopt;
  }
  return value;
}

std::optional<BBox> parse_bbox(sv text) {
  std::vector<std::int64_t> v;
  for (const auto part : std::views::split(text, ',')) {
    const auto n = parse_number<std::int64_t>(sv(part.begin(), part.end()));
    if (!n) {
      return std::nullopt;
    }
    v.push_back(*n);
  }
  if (v.size() != 4 || v.at(0) < 0 || v.at(1) < 0 || v.at(2) < 1 || v.at(3) < 1) {
    return std::nullopt;
  }
  return BBox{.x = v.at(0), .y = v.at(1), .w = v.at(2), .h = v.at(3)};
}

// UTF-8 code points: the lengths in design.md 8 count characters, not bytes.
std::size_t characters(sv text) {
  constexpr unsigned kTopTwoBits = 0xC0U;
  constexpr unsigned kContinuation = 0x80U;  // 10xxxxxx continues a code point
  return static_cast<std::size_t>(std::ranges::count_if(
      text, [](char c) { return (static_cast<unsigned char>(c) & kTopTwoBits) != kContinuation; }));
}

std::optional<Choice> choose(const Flag& flag, sv text) {
  const auto it = std::ranges::find(flag.values, text);
  if (it == flag.values.end()) {
    return std::nullopt;
  }
  return Choice{static_cast<std::size_t>(it - flag.values.begin())};
}

std::optional<std::vector<Choice>> choose_list(const Flag& flag, sv text) {
  std::vector<Choice> out;
  for (const auto part : std::views::split(text, ',')) {
    const auto choice = choose(flag, sv(part.begin(), part.end()));
    if (!choice) {
      return std::nullopt;
    }
    out.push_back(*choice);
  }
  return out;
}

template <class T>
std::optional<Value> in_range(const Flag& flag, std::optional<T> value) {
  if (!value || !std::isfinite(static_cast<double>(*value)) ||
      static_cast<double>(*value) < flag.min || static_cast<double>(*value) > flag.max) {
    return std::nullopt;
  }
  return *value;
}

// The value of `text` as `flag` types it; nullopt when it is not one.
std::optional<Value> typed(const Flag& flag, sv text) {
  switch (flag.kind) {
    case Kind::kString: {
      const auto n = static_cast<double>(characters(text));
      return n >= flag.min && n <= flag.max ? std::optional<Value>(std::string(text))
                                            : std::nullopt;
    }
    case Kind::kPath:
      return text.empty() ? std::nullopt : std::optional<Value>(fs::path(text));
    case Kind::kInt:
      return in_range(flag, parse_number<std::int64_t>(text));
    case Kind::kNumber:
      return in_range(flag, parse_number<double>(text));
    case Kind::kTime:
      return parse_time(text);
    case Kind::kBBox:
      return parse_bbox(text);
    case Kind::kEnum:
      return choose(flag, text);
    case Kind::kList:
      return choose_list(flag, text);
    case Kind::kSwitch:
      return text == "true" ? std::optional<Value>(true) : std::nullopt;
  }
  return std::nullopt;
}

std::variant<Value, Error> convert(const CommandSpec& spec, const Flag& flag, sv text) {
  if (auto value = typed(flag, text)) {
    return *std::move(value);
  }
  json details{{"value", text}};
  if (!flag.values.empty()) {
    details.emplace("supported", flag.values);
  }
  if (flag.kind == Kind::kInt || flag.kind == Kind::kNumber || flag.kind == Kind::kString) {
    details.emplace("min", flag.min);
    details.emplace("max", flag.max);
  }
  return invalid(spec, flag, "invalid value", std::move(details));
}

std::optional<sv> effective(const CommandSpec& spec, const RawRequest& raw, sv name) {
  if (const auto it = raw.flags.find(name); it != raw.flags.end()) {
    return it->second;
  }
  return find_flag(spec, name)->fallback;
}

bool allowed(const CommandSpec& spec, const RawRequest& raw, const Flag& flag) {
  return flag.with.empty() || std::ranges::any_of(flag.with, [&](sv condition) {
           const std::size_t eq = condition.find('=');
           const sv name = condition.substr(0, eq);
           return eq == sv::npos ? raw.flags.contains(name)
                                 : effective(spec, raw, name) == condition.substr(eq + 1);
         });
}

std::optional<Error> group_error(const CommandSpec& spec, const RawRequest& raw, const Flag& flag) {
  json members = json::array();
  std::size_t given = 0;
  for (const Flag& member : spec.flags) {
    if (member.group == flag.group) {
      members.push_back("--" + std::string(member.name));
      given += raw.flags.contains(member.name) ? 1 : 0;
    }
  }
  if (given == 1) {
    return std::nullopt;
  }
  return invalid(spec, flag, "give exactly one of " + members.dump(), {{"flags", members}});
}

std::optional<Error> rule_error(const CommandSpec& spec, const RawRequest& raw) {
  for (const Flag& flag : spec.flags) {
    const bool given = raw.flags.contains(flag.name);
    if (given && !allowed(spec, raw, flag)) {
      return invalid(spec, flag, "only valid with one of " + json(flag.with).dump(),
                     {{"with", flag.with}});
    }
    if (!given && flag.required && allowed(spec, raw, flag)) {
      return invalid(spec, flag, "required");
    }
    const bool group_start =
        !flag.group.empty() && &*std::ranges::find(spec.flags, flag.group, &Flag::group) == &flag;
    if (auto error = group_start ? group_error(spec, raw, flag) : std::nullopt) {
      return error;
    }
  }
  return std::nullopt;
}

}  // namespace

Error invalid(const CommandSpec& spec, const Flag& flag, const std::string& message, json details) {
  details.emplace("flag", "--" + std::string(flag.name));
  details.emplace("usage", usage(spec));
  return {
      .code = ErrorCode::kInvalidArgument,
      .message = "--" + std::string(flag.name) + ": " + message,
      .details = std::move(details),
  };
}

std::variant<Values, Error> values_of(const RawRequest& raw) {
  const CommandSpec& spec = kCommands.at(static_cast<std::size_t>(raw.command));
  const Flag& session = *find_flag(spec, "session");
  if (raw.session && !typed(session, *raw.session)) {
    return std::get<Error>(convert(spec, session, *raw.session));
  }
  for (const auto& [name, text] : raw.flags) {
    const Flag* flag = find_flag(spec, name);
    if (flag == nullptr || flag->name == "session") {
      return invalid(spec, Flag{.name = name, .kind = Kind::kString}, "unknown flag");
    }
  }
  Values values;
  for (const Flag& flag : spec.flags) {
    const auto given = raw.flags.find(flag.name);
    if (given == raw.flags.end()) {
      continue;
    }
    auto value = convert(spec, flag, given->second);
    if (auto* error = std::get_if<Error>(&value)) {
      return std::move(*error);
    }
    values.emplace(flag.name, std::get<Value>(std::move(value)));
  }
  if (auto error = rule_error(spec, raw)) {
    return *std::move(error);
  }
  for (const Flag& flag : spec.flags) {
    if (flag.fallback && !values.contains(flag.name) && allowed(spec, raw, flag)) {
      values.emplace(flag.name, std::get<Value>(convert(spec, flag, *flag.fallback)));
    }
  }
  return values;
}

}  // namespace democue::proto
