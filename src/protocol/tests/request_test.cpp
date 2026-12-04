#include "democue/protocol/request.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "argv.h"
#include "democue/protocol/commands.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/time.h"
#include "democue/shared/report_names.h"

namespace {

namespace proto = democue::proto;
using Parsed = std::variant<proto::Request, proto::Error>;

Parsed parse(const std::vector<std::string_view>& argv) {
  const auto raw = proto::read_argv(argv);
  EXPECT_TRUE(std::holds_alternative<proto::RawRequest>(raw));
  return proto::parse_request(std::get<proto::RawRequest>(raw));
}

Parsed parse_line(std::string_view line) { return parse(democue::test::argv_of(line)); }

template <class T>
T args_of(const Parsed& parsed) {
  const auto* request = std::get_if<proto::Request>(&parsed);
  EXPECT_NE(request, nullptr) << std::get<proto::Error>(parsed).message;
  return request != nullptr ? std::get<T>(request->args) : T{};
}

std::optional<std::string> rejected_flag(const Parsed& parsed) {
  const auto* error = std::get_if<proto::Error>(&parsed);
  return error != nullptr ? std::optional(error->details.value("flag", "")) : std::nullopt;
}

TEST(RequestTest, StartTakesFileInputsAndDefaults) {
  const auto start = args_of<proto::StartArgs>(
      parse_line("start --video-kind file --video /v/a.mp4 --audio-kind file --audio /v/b.wav"));
  EXPECT_EQ(start.video, std::filesystem::path("/v/a.mp4"));
  EXPECT_EQ(start.audio_kind, proto::AudioKind::kFile);
  EXPECT_EQ(start.audio, std::filesystem::path("/v/b.wav"));
  EXPECT_EQ(start.speed, 1.0);
  EXPECT_EQ(start.audio_offset_ms, 0);
  EXPECT_EQ(start.out, std::filesystem::path("./sessions"));
  EXPECT_EQ(start.model_dir, std::nullopt);
  const auto from_video = args_of<proto::StartArgs>(
      parse_line("start --video-kind file --video a --audio-kind from_video --speed 8 "
                 "--audio-offset-ms -3600000"));
  EXPECT_EQ(from_video.audio_kind, proto::AudioKind::kFromVideo);
  EXPECT_EQ(from_video.audio, std::nullopt);
  EXPECT_EQ(from_video.speed, 8.0);
  EXPECT_EQ(from_video.audio_offset_ms, -3600000);
}

// start and analyze may name the model directory; report, which loads no model, may not.
TEST(RequestTest, StartAndAnalyzeTakeAModelDirectory) {
  EXPECT_EQ(args_of<proto::StartArgs>(
                parse_line("start --video-kind file --video a --audio-kind from_video "
                           "--model-dir /m"))
                .model_dir,
            std::filesystem::path("/m"));
  EXPECT_EQ(args_of<proto::AnalyzeArgs>(parse_line("analyze --video a --model-dir /m")).model_dir,
            std::filesystem::path("/m"));
  EXPECT_TRUE(std::holds_alternative<proto::Error>(
      proto::read_argv(democue::test::argv_of("report --model-dir /m"))));
}

// The narration language is Korean unless start or analyze names English.
TEST(RequestTest, StartAndAnalyzeTakeTheNarrationLanguage) {
  constexpr std::string_view kStart = "start --video-kind file --video a --audio-kind from_video";
  EXPECT_EQ(args_of<proto::StartArgs>(parse_line(kStart)).lang, proto::Lang::kKo);
  EXPECT_EQ(args_of<proto::StartArgs>(parse_line(std::string(kStart) + " --lang en")).lang,
            proto::Lang::kEn);
  EXPECT_EQ(args_of<proto::AnalyzeArgs>(parse_line("analyze --video a")).lang, proto::Lang::kKo);
  EXPECT_EQ(args_of<proto::AnalyzeArgs>(parse_line("analyze --video a --lang en")).lang,
            proto::Lang::kEn);
  EXPECT_EQ(rejected_flag(parse_line("analyze --video a --lang fr")), "--lang");
}

TEST(RequestTest, StopAndObserveDefaults) {
  EXPECT_EQ(args_of<proto::StopArgs>(parse_line("stop")).drain_timeout_ms, 5000);
  const auto now = args_of<proto::ObserveArgs>(parse_line("observe"));
  EXPECT_EQ(now.at, std::nullopt);
  EXPECT_FALSE(now.include_subtitles);
  EXPECT_EQ(now.min_confidence, 0.0);
  EXPECT_EQ(now.max_blocks, 200);
  const auto past =
      args_of<proto::ObserveArgs>(parse_line("observe --at s:183000 --include-subtitles"));
  ASSERT_TRUE(past.at.has_value());
  EXPECT_EQ(std::get<proto::SessionMs>(past.at.value_or(proto::TimeArg{})).t_ms, 183000);
  EXPECT_TRUE(past.include_subtitles);
}

TEST(RequestTest, CheckTakesTextAndTimes) {
  const auto check = args_of<proto::CheckArgs>(parse({
      "democue",
      "check",
      "--text",
      "도착 후에는",
      "--start",
      "2026-11-28T11:30:10.000Z",
      "--end",
      "s:13000",
      "--hint",
      "none",
      "--wait-final-ms",
      "2000",
  }));
  EXPECT_EQ(check.text, "도착 후에는");
  EXPECT_TRUE(std::holds_alternative<proto::WallTime>(check.start));
  EXPECT_TRUE(check.end.has_value());
  EXPECT_EQ(check.hint, democue::Hint::kNone);
  EXPECT_EQ(check.wait_final_ms, 2000);
}

// The CLI reads --text-file and sends --text; a request that still names the file is refused.
TEST(RequestTest, AnUnreadTextFileIsRefused) {
  const proto::RawRequest unread{
      .command = proto::Command::kCheck,
      .session = std::nullopt,
      .flags = {{"text-file", "/t.txt"}, {"start", "s:0"}},
  };
  EXPECT_EQ(rejected_flag(proto::parse_request(unread)), "--text-file");
}

TEST(RequestTest, WaitChangeConditionIsTheOneGiven) {
  const auto fuzzy = args_of<proto::WaitChangeArgs>(
      parse_line("wait-change --timeout-ms 8000 --text-appears 도착"));
  const auto& appears = std::get<proto::TextAppears>(fuzzy.condition);
  EXPECT_EQ(appears.text, "도착");
  EXPECT_EQ(appears.match, proto::MatchMode::kFuzzy);
  EXPECT_EQ(appears.min_similarity, 0.85);
  EXPECT_EQ(appears.pattern.has_value(), false);
  EXPECT_EQ(fuzzy.timeout_ms, 8000);

  const auto gone = args_of<proto::WaitChangeArgs>(
      parse_line("wait-change --timeout-ms 10 --text-disappears 로딩 --region 0,0,8,8"));
  const auto& disappears = std::get<proto::TextDisappears>(gone.condition);
  EXPECT_EQ(disappears.text, "로딩");
  EXPECT_EQ(disappears.region.value_or(proto::BBox{}).w, 8);

  const auto stable = args_of<proto::WaitChangeArgs>(
      parse_line("wait-change --timeout-ms 10 --stable --no-require-ocr"));
  EXPECT_EQ(std::get<proto::Stable>(stable.condition).for_ms, 500);
  EXPECT_FALSE(std::get<proto::Stable>(stable.condition).require_ocr);

  const auto region = args_of<proto::WaitChangeArgs>(
      parse_line("wait-change --timeout-ms 10 --region-change 96,210,320,52"));
  const auto& changed = std::get<proto::RegionChange>(region.condition);
  EXPECT_EQ(changed.region.x, 96);
  EXPECT_EQ(changed.region.h, 52);
  EXPECT_EQ(changed.min_area_ratio, 0.1);

  const auto scene = args_of<proto::WaitChangeArgs>(
      parse_line("wait-change --timeout-ms 0 --scene-change --after-scene 44"));
  EXPECT_EQ(std::get<proto::SceneChange>(scene.condition).after_scene, 44);
}

// An invalid pattern is an argument error before any daemon sees it.
TEST(RequestTest, RegexPatternsAreCompiled) {
  const auto regex = args_of<proto::WaitChangeArgs>(
      parse_line("wait-change --timeout-ms 10 --text-appears 도착.* --match regex"));
  EXPECT_TRUE(std::get<proto::TextAppears>(regex.condition).pattern.has_value());
  EXPECT_EQ(rejected_flag(parse_line("wait-change --timeout-ms 10 --text-appears ( --match regex")),
            "--text-appears");
}

TEST(RequestTest, ReportAndAnalyzeShareTheFilters) {
  const auto report = args_of<proto::ReportArgs>(
      parse_line("report --types content_sync,pipeline_gap --include-ok --cursor o:200"));
  EXPECT_EQ(report.query.types,
            (std::vector{democue::ItemType::kContentSync, democue::ItemType::kPipelineGap}));
  EXPECT_TRUE(report.query.include_ok);
  EXPECT_EQ(report.query.limit, 200);
  EXPECT_EQ(report.cursor, "o:200");
  const auto analyze = args_of<proto::AnalyzeArgs>(parse_line(
      "analyze --video a.mp4 --tts-audio n.wav --tts-offset-ms 1200 --min-severity 0.5"));
  EXPECT_EQ(analyze.tts_audio, std::filesystem::path("n.wav"));
  EXPECT_EQ(analyze.tts_offset_ms, 1200);
  EXPECT_EQ(analyze.query.min_severity, 0.5);
  EXPECT_TRUE(analyze.query.types.empty());
}

TEST(RequestTest, SessionIsGlobal) {
  const auto parsed = parse_line("wait-speech-end --timeout-ms 100 --session s-1");
  ASSERT_TRUE(std::holds_alternative<proto::Request>(parsed));
  EXPECT_EQ(std::get<proto::Request>(parsed).session, "s-1");
  EXPECT_TRUE(
      std::get<proto::WaitSpeechEndArgs>(std::get<proto::Request>(parsed).args).require_final);
}

}  // namespace
