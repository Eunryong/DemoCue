#include "democue/protocol/commands.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "argv.h"
#include "democue/protocol/errors.h"
#include "democue_test/schema.h"

namespace {

namespace proto = democue::proto;
using democue::test::argv_of;

TEST(CommandsTest, ArgvSplitsIntoCommandFlagsAndSession) {
  const auto raw =
      proto::read_argv(argv_of("wait-change --timeout-ms 800 --stable --session s-1 --for-ms 200"));
  ASSERT_TRUE(std::holds_alternative<proto::RawRequest>(raw));
  const auto& request = std::get<proto::RawRequest>(raw);
  EXPECT_EQ(request.command, proto::Command::kWaitChange);
  EXPECT_EQ(request.session, "s-1");
  EXPECT_EQ(request.flags, (decltype(request.flags){
                               {"timeout-ms", "800"}, {"stable", "true"}, {"for-ms", "200"}}));
}

// Values are taken as typed, even one that looks like a flag.
TEST(CommandsTest, AValueMayStartWithDashes) {
  const auto raw = proto::read_argv(argv_of("check --text --start --start s:0"));
  ASSERT_TRUE(std::holds_alternative<proto::RawRequest>(raw));
  EXPECT_EQ(std::get<proto::RawRequest>(raw).flags.at("text"), "--start");
}

TEST(CommandsTest, SyntaxErrorsNameTheFlagAndTheUsage) {
  // {the flag the error names, the command line}
  const std::vector<std::pair<std::string_view, std::string_view>> cases{
      {"", ""},
      {"", "record"},
      {"--at", "observe --at"},
      {"--at", "observe --at s:1 --at s:2"},
      {"--session", "observe --session s-1 --session s-2"},
      {"s:1", "observe s:1"},
      {"--frames", "observe --frames 3"},
      {"--cursor", "analyze --video a.mp4 --cursor o:1"},
  };
  for (const auto& [flag, line] : cases) {
    const auto raw = proto::read_argv(argv_of(line));
    ASSERT_TRUE(std::holds_alternative<proto::Error>(raw)) << line;
    const auto& error = std::get<proto::Error>(raw);
    EXPECT_EQ(error.code, proto::ErrorCode::kInvalidArgument);
    EXPECT_EQ(error.details.value("flag", ""), flag) << line;
    EXPECT_TRUE(error.details.at("usage").get<std::string>().starts_with("democue ")) << line;
  }
}

proto::RawRequest raw_of(std::string_view line) {
  auto raw = proto::read_argv(argv_of(line));
  EXPECT_TRUE(std::holds_alternative<proto::RawRequest>(raw)) << line;
  return std::get<proto::RawRequest>(std::move(raw));
}

// design.md 8.6 and R-9: the CLI outwaits the daemon's own deadline by a margin, never forever,
// except for report and analyze, which run as long as the work takes.
TEST(CommandsTest, ReplyTimeoutCoversTheCommandsOwnWait) {
  using std::chrono::milliseconds;
  EXPECT_EQ(proto::reply_timeout(raw_of("observe")), milliseconds{5000});
  EXPECT_EQ(proto::reply_timeout(raw_of("wait-change --timeout-ms 800 --stable")),
            milliseconds{5800});
  EXPECT_EQ(proto::reply_timeout(raw_of("check --text a --start s:0 --wait-final-ms 2000")),
            milliseconds{7000});
  EXPECT_EQ(proto::reply_timeout(raw_of("stop")), milliseconds{15000});
  EXPECT_EQ(proto::reply_timeout(raw_of("start --video-kind file")), milliseconds{120000});
  EXPECT_EQ(proto::reply_timeout(raw_of("report")), std::nullopt);
  EXPECT_EQ(proto::reply_timeout(raw_of("analyze")), std::nullopt);
}

TEST(CommandsTest, RequestLineCarriesFlagsAsTypedAndSwitchesAsTrue) {
  const auto line = nlohmann::json::parse(
      proto::request_line(raw_of("observe --at s:183000 --include-subtitles --session s-1")));
  EXPECT_EQ(line, (nlohmann::json{
                      {"cmd", "observe"},
                      {"args", {{"at", "s:183000"}, {"include-subtitles", true}}},
                      {"session", "s-1"},
                  }));
  EXPECT_EQ(nlohmann::json::parse(proto::request_line(raw_of("stop"))).at("session"), nullptr);
}

TEST(CommandsTest, ARequestLineReadsBackAsTheRequestItCarries) {
  const auto raw =
      proto::read_argv(argv_of("observe --at s:1000 --include-subtitles --session s-1"));
  ASSERT_TRUE(std::holds_alternative<proto::RawRequest>(raw));
  const auto& sent = std::get<proto::RawRequest>(raw);
  const auto read = proto::read_request_line(proto::request_line(sent));
  ASSERT_TRUE(std::holds_alternative<proto::RawRequest>(read));
  const auto& got = std::get<proto::RawRequest>(read);
  EXPECT_EQ(got.command, sent.command);
  EXPECT_EQ(got.session, sent.session);
  EXPECT_EQ(got.flags, sent.flags);
}

// The socket is a boundary: a line that is not a request is INVALID_ARGUMENT, never a throw.
TEST(CommandsTest, AMalformedRequestLineIsInvalidArgument) {
  for (const std::string_view line : {
           R"(not json)",
           R"([1])",
           R"({"args":{}})",
           R"({"cmd":"record","args":{}})",
           R"({"cmd":"observe","args":[]})",
           R"({"cmd":"observe","args":{"at":5}})",
           R"({"cmd":"observe","args":{},"session":7})",
       }) {
    const auto read = proto::read_request_line(line);
    ASSERT_TRUE(std::holds_alternative<proto::Error>(read)) << line;
    EXPECT_EQ(std::get<proto::Error>(read).code, proto::ErrorCode::kInvalidArgument) << line;
  }
}

TEST(CommandsTest, UsageShowsRequiredGroupsAndOptions) {
  EXPECT_EQ(proto::usage(proto::kCommands.at(static_cast<std::size_t>(proto::Command::kCheck))),
            "democue check (--text <text> | --text-file <path>) --start <time> [--end <time>] "
            "[--hint <auto|screen|none>] [--wait-final-ms <int>] [--session <text>]");
}

// The schema's meta.command enum is a hand-synced copy of the table.
TEST(CommandsTest, SchemaCommandNamesEqualTheTable) {
  auto names = democue::test::load_schema("envelope.json")
                   .at("$defs")
                   .at("Meta")
                   .at("properties")
                   .at("command")
                   .at("enum");
  std::vector<std::string> table;
  table.reserve(proto::kCommands.size());
  for (const proto::CommandSpec& spec : proto::kCommands) {
    table.emplace_back(spec.name);
  }
  names.erase(names.end() - 1);  // null: argv named no command
  EXPECT_EQ(names.get<std::vector<std::string>>(), table);
}

// valid_envelope checks an ok reply's data against schemas/<command>.json, so every command needs
// one (CONTRIBUTING.md 4: a response field and its schema change together).
TEST(CommandsTest, EveryCommandHasADataSchema) {
  for (const proto::CommandSpec& spec : proto::kCommands) {
    const std::filesystem::path file =
        std::filesystem::path(DEMOCUE_SCHEMAS) / (std::string(spec.name) + ".json");
    EXPECT_TRUE(std::filesystem::exists(file)) << file;
  }
}

}  // namespace
