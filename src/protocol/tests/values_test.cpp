#include "values.h"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "argv.h"
#include "democue/protocol/commands.h"
#include "democue/protocol/errors.h"

namespace {

namespace proto = democue::proto;
using Checked = std::variant<proto::Values, proto::Error>;

Checked check_raw(const proto::RawRequest& raw) { return proto::values_of(raw); }

Checked check(const std::vector<std::string_view>& argv) {
  const auto raw = proto::read_argv(argv);
  EXPECT_TRUE(std::holds_alternative<proto::RawRequest>(raw));
  return check_raw(std::get<proto::RawRequest>(raw));
}

Checked check_line(std::string_view line) { return check(democue::test::argv_of(line)); }

// The flag an argument error names, or nullopt when the flags are valid.
std::optional<std::string> rejected_flag(const Checked& checked) {
  const auto* error = std::get_if<proto::Error>(&checked);
  if (error == nullptr) {
    return std::nullopt;
  }
  EXPECT_EQ(error->code, proto::ErrorCode::kInvalidArgument);
  EXPECT_TRUE(error->details.contains("usage"));
  return error->details.value("flag", "");
}

TEST(ValuesTest, EachRuleRejectsItsViolation) {
  // {the flag the error names, the command line}
  const std::vector<std::pair<std::string_view, std::string_view>> cases{
      {"--at", "observe --at 11:30"},
      {"--max-blocks", "observe --max-blocks 0"},
      {"--max-blocks", "observe --max-blocks 501"},
      {"--max-blocks", "observe --max-blocks 2.5"},
      {"--min-confidence", "observe --min-confidence 1.01"},
      {"--min-confidence", "observe --min-confidence nan"},
      {"--drain-timeout-ms", "stop --drain-timeout-ms -1"},
      {"--drain-timeout-ms", "stop --drain-timeout-ms 30001"},
      {"--video-kind", "start --video a --audio-kind from_video"},
      {"--audio", "start --video-kind file --video a --audio-kind file"},
      {"--audio", "start --video-kind file --video a --audio-kind from_video --audio b.wav"},
      {"--speed", "start --video-kind file --video a --audio-kind from_video --speed 8.5"},
      {
          "--audio-offset-ms",
          "start --video-kind file --video a --audio-kind from_video --audio-offset-ms 3600001",
      },
      {"--profile", "start --video-kind file --video a --audio-kind from_video --profile fast"},
      {"--text", "check --start s:0"},
      {"--text", "check --text a --text-file t.txt --start s:0"},
      {"--start", "check --text a"},
      {"--hint", "check --text a --start s:0 --hint maybe"},
      {"--wait-final-ms", "check --text a --start s:0 --wait-final-ms 10001"},
      {"--timeout-ms", "wait-change --scene-change"},
      {"--timeout-ms", "wait-change --timeout-ms 60001 --scene-change"},
      {"--text-appears", "wait-change --timeout-ms 10"},
      {"--text-appears", "wait-change --timeout-ms 10 --stable --scene-change"},
      {"--match", "wait-change --timeout-ms 10 --scene-change --match exact"},
      {"--for-ms", "wait-change --timeout-ms 10 --scene-change --for-ms 100"},
      {"--region", "wait-change --timeout-ms 10 --stable --region 0,0,10,10"},
      {"--after-scene", "wait-change --timeout-ms 10 --stable --after-scene 3"},
      {"--min-area-ratio", "wait-change --timeout-ms 10 --text-appears a --min-area-ratio 0.5"},
      {"--region-change", "wait-change --timeout-ms 10 --region-change 0,0,0,10"},
      {"--region-change", "wait-change --timeout-ms 10 --region-change -1,0,5,10"},
      {"--region-change", "wait-change --timeout-ms 10 --region-change 0,0,5"},
      {"--region-change", "wait-change --timeout-ms 10 --region-change 0,0,5,5,5"},
      {"--timeout-ms", "wait-speech-end"},
      {"--types", "report --types speech_fidelity,typo"},
      {"--types", "report --types content_sync,"},
      {"--limit", "report --limit 1001"},
      {"--video", "analyze --script-file s.txt"},
      {"--tts-offset-ms", "analyze --video a.mp4 --tts-offset-ms 100"},
  };
  for (const auto& [flag, line] : cases) {
    EXPECT_EQ(rejected_flag(check_line(line)), flag) << line;
  }
  EXPECT_EQ(rejected_flag(check({"democue", "observe", "--session", ""})), "--session");
  EXPECT_EQ(rejected_flag(check({"democue", "check", "--text", "", "--start", "s:0"})), "--text");
}

TEST(ValuesTest, EachRuleAcceptsAValidCase) {
  for (const std::string_view line : {
           "start --video-kind file --video a --audio-kind file --audio b.wav --speed 0.1",
           "stop --drain-timeout-ms 30000",
           "observe --at 2026-11-28T11:30:10.000Z --max-blocks 500 --min-confidence 1",
           "check --text-file t.txt --start s:0 --end s:60000 --hint screen",
           "wait-change --timeout-ms 60000 --text-appears a --match exact --region 0,0,1,1",
           "wait-change --timeout-ms 0 --region-change 0,0,5,5 --min-area-ratio 0.5",
           "wait-speech-end --timeout-ms 0 --no-require-final",
           "report --types speech_fidelity,internal_consistency --limit 1",
           "analyze --video a.mp4 --tts-audio n.wav --tts-offset-ms -3600000",
       }) {
    EXPECT_EQ(rejected_flag(check_line(line)), std::nullopt) << line;
  }
}

TEST(ValuesTest, LaterStageInputKindsAreRejectedWithWhatIsSupported) {
  const auto live = check_line("start --video-kind live --video cam0 --audio-kind loopback");
  ASSERT_TRUE(std::holds_alternative<proto::Error>(live));
  EXPECT_EQ(std::get<proto::Error>(live).details.at("supported"), nlohmann::json{"file"});
  const auto loopback = check_line("start --video-kind file --video a --audio-kind loopback");
  ASSERT_TRUE(std::holds_alternative<proto::Error>(loopback));
  EXPECT_EQ(std::get<proto::Error>(loopback).details.at("supported"),
            (nlohmann::json{"file", "from_video"}));
}

// design.md 8.5 counts characters: 2,000 Hangul syllables are 6,000 bytes.
TEST(ValuesTest, TextLengthCountsCharacters) {
  constexpr int kMaxCharacters = 2000;
  std::string text;
  for (int i = 0; i < kMaxCharacters; ++i) {
    text += "가";
  }
  EXPECT_EQ(rejected_flag(check({"democue", "check", "--text", text, "--start", "s:0"})),
            std::nullopt);
  text += "가";
  EXPECT_EQ(rejected_flag(check({"democue", "check", "--text", text, "--start", "s:0"})), "--text");
}

TEST(ValuesTest, DefaultsFillOnlyFlagsThatApply) {
  const auto checked = check_line("wait-change --timeout-ms 10 --text-appears a");
  ASSERT_TRUE(std::holds_alternative<proto::Values>(checked));
  const auto& values = std::get<proto::Values>(checked);
  EXPECT_TRUE(values.contains("match"));
  EXPECT_TRUE(values.contains("min-similarity"));
  EXPECT_FALSE(values.contains("for-ms"));
  EXPECT_FALSE(values.contains("min-area-ratio"));
}

// The daemon checks request lines the CLI did not make.
TEST(ValuesTest, WireFlagsAreCheckedToo) {
  const auto observe = [](std::string name, std::string value) {
    return proto::RawRequest{
        .command = proto::Command::kObserve,
        .session = std::nullopt,
        .flags = {{std::move(name), std::move(value)}},
    };
  };
  EXPECT_EQ(rejected_flag(check_raw(observe("frames", "3"))), "--frames");
  EXPECT_EQ(rejected_flag(check_raw(observe("session", "s-1"))), "--session");
  EXPECT_EQ(rejected_flag(check_raw(observe("include-subtitles", "false"))), "--include-subtitles");
}

}  // namespace
