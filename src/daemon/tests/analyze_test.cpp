#include "analyze.h"

#include <gtest/gtest.h>
#include <sys/socket.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "democue/engine.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/framing.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/shared/report_names.h"
#include "democue_test/schema.h"
#include "democue_test/temp_path.h"
#include "fake_engines.h"
#include "models.h"
#include "server.h"

namespace democue::daemon {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;

constexpr double kSecondsPerScreen = 1;
constexpr std::int64_t kVideoMs = 3'000;  // three screens
constexpr std::int64_t kTtsOffsetMs = 200;
constexpr std::int64_t kLimit = 200;  // design.md 8.8 default

class AnalyzeTest : public testing::Test {
 protected:
  void SetUp() override {
    fs::create_directories(runtime_.dir);
    fakes::write_screens_video(dir_ / "screens.avi", kSecondsPerScreen);
    fakes::write_tone_bursts(dir_ / "narration.wav");
    std::ofstream(dir_ / "script.txt") << "도착했어요\n";
  }
  void TearDown() override { fs::remove_all(dir_); }

  [[nodiscard]] proto::AnalyzeArgs args() const {
    return {
        .video = dir_ / "screens.avi",
        .tts_audio = dir_ / "narration.wav",
        .tts_offset_ms = kTtsOffsetMs,
        .script_file = dir_ / "script.txt",
        .out = dir_ / "sessions",
        .model_dir = std::nullopt,
        .lang = proto::Lang::kKo,
        .query = {.types = {}, .min_severity = 0, .include_ok = true, .limit = kLimit},
    };
  }

  std::pair<proto::Meta, proto::Reply> run(const proto::AnalyzeArgs& analyze_args,
                                           const LoadEngines& load = fakes::load_fake_engines) {
    return analyze(analyze_args, {.files = model_files(dir_ / "models"), .load = load});
  }

  // serve --conn-fd on one end of a socketpair: the reply to `line`, checked as the CLI prints it,
  // once the server has returned.
  json serve_once(const json& line) {
    std::array<int, 2> ends{};
    EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, ends.data()), 0);
    const proto::UniqueFd ours(ends.at(0));
    std::thread server([&] {
      serve_connection(ends.at(1),
                       {.files = model_files(dir_ / "models"), .load = fakes::load_fake_engines});
    });
    EXPECT_EQ(proto::write_line(ours.get(), line.dump(), std::nullopt), std::nullopt);
    const auto reply = proto::read_line(ours.get(), std::nullopt);
    server.join();
    const auto* text = std::get_if<std::string>(&reply);
    EXPECT_NE(text, nullptr);
    const std::string printed = text != nullptr ? *text + '\n' : "";
    EXPECT_TRUE(democue::test::valid_envelope(printed));
    return json::parse(printed, nullptr, false);
  }

  // The last line of the log root's session list, or the last one for `id`.
  [[nodiscard]] std::optional<proto::SessionRecord> record(
      const std::optional<std::string>& id = std::nullopt) const {
    return std::get<std::optional<proto::SessionRecord>>(
        proto::find_session(dir_ / "sessions" / proto::kSessionsFile, id));
  }

  [[nodiscard]] const fs::path& dir() const { return dir_; }

 private:
  fs::path dir_ = democue::test::unique_temp_path("analyze");
  proto::RuntimeDir runtime_{
      .dir = dir_ / "run",
      .socket = dir_ / "run" / "democued.sock",
      .lock = dir_ / "run" / "democued.lock",
      .registry = dir_ / "run" / "sessions.jsonl",
      .daemon_log = dir_ / "run" / "democued.log",
  };
};

proto::Error error_of(const std::pair<proto::Meta, proto::Reply>& result) {
  EXPECT_TRUE(std::holds_alternative<proto::Error>(result.second));
  return std::holds_alternative<proto::Error>(result.second) ? std::get<proto::Error>(result.second)
                                                             : proto::Error{};
}

TEST_F(AnalyzeTest, TheReplyIsTheReportOfANewRegisteredLogDir) {
  const auto [meta, reply] = run(args());
  ASSERT_TRUE(std::holds_alternative<json>(reply)) << std::get<proto::Error>(reply).message;
  const json& data = std::get<json>(reply);
  EXPECT_TRUE(democue::test::matches_schema(democue::test::load_schema("analyze.json"), data));
  const std::string id = data.at("session_id");
  EXPECT_TRUE(std::regex_match(id, std::regex(R"(a-\d{8}-\d{6})"))) << id;
  EXPECT_EQ(meta.session_id, id);
  EXPECT_EQ(data.at("processing").at("dropped_total"), 0);
  EXPECT_EQ(data.at("input").at("audio_source"), "tts_file");
  EXPECT_EQ(data.at("input").at("tts_offset_ms"), kTtsOffsetMs);
  EXPECT_EQ(data.at("input").at("script"), "text_only");
  EXPECT_FALSE(data.at("partial").get<bool>());
  const fs::path log_dir = dir() / "sessions" / id;
  EXPECT_TRUE(fs::exists(log_dir / "analyze.json"));
  EXPECT_TRUE(fs::exists(log_dir / "script.txt"));
  const auto registered = record(id);
  ASSERT_TRUE(registered.has_value());
  EXPECT_EQ(registered.value_or(proto::SessionRecord{}).log_dir, log_dir);
}

TEST_F(AnalyzeTest, TheReportFiltersOfTheRequestApply) {
  proto::AnalyzeArgs filtered = args();
  filtered.query.include_ok = false;
  filtered.query.min_severity = 1;
  filtered.query.types = {ItemType::kPipelineGap};
  const auto [meta, reply] = run(filtered);
  ASSERT_TRUE(std::holds_alternative<json>(reply));
  // Offline nothing is dropped, so no scene lacks its OCR.
  EXPECT_EQ(std::get<json>(reply).at("items"), json::array());
}

TEST_F(AnalyzeTest, AMissingInputIsAnArgumentErrorNamingItsFlagBeforeAnyLogDir) {
  const fs::path missing = dir() / "missing";
  std::vector<std::pair<std::string, proto::AnalyzeArgs>> cases(3, {"", args()});
  cases.at(0).first = "--video";
  cases.at(0).second.video = missing;
  cases.at(1).first = "--tts-audio";
  cases.at(1).second.tts_audio = missing;
  cases.at(2).first = "--script-file";
  cases.at(2).second.script_file = missing;
  for (const auto& [flag, analyze_args] : cases) {
    const proto::Error error = error_of(run(analyze_args));
    EXPECT_EQ(error.code, proto::ErrorCode::kInvalidArgument) << flag;
    EXPECT_EQ(error.details.value("flag", ""), flag);
  }
  EXPECT_FALSE(fs::exists(dir() / "sessions"));
}

TEST_F(AnalyzeTest, ATtsOffsetOutsideTheVideoIsAnArgumentError) {
  for (const std::int64_t offset : {kVideoMs, -kVideoMs}) {
    proto::AnalyzeArgs shifted = args();
    shifted.tts_offset_ms = offset;
    const proto::Error error = error_of(run(shifted));
    EXPECT_EQ(error.code, proto::ErrorCode::kInvalidArgument) << offset;
    EXPECT_EQ(error.details.value("flag", ""), "--tts-offset-ms");
  }
}

TEST_F(AnalyzeTest, AModelThatFailsToLoadIsModelLoadFailedAndRegistersNothing) {
  const auto broken = [](const ModelFiles& /*files*/, const std::string& /*language*/) -> Engines {
    throw std::runtime_error("broken model");
  };
  EXPECT_EQ(error_of(run(args(), broken)).code, proto::ErrorCode::kModelLoadFailed);
  EXPECT_EQ(record(), std::nullopt);
}

TEST_F(AnalyzeTest, AnUndecodableVideoIsSourceUnavailable) {
  std::ofstream(dir() / "broken.avi") << "not a video";
  proto::AnalyzeArgs with_tts = args();
  with_tts.video = dir() / "broken.avi";
  proto::AnalyzeArgs without_tts = with_tts;
  without_tts.tts_audio.reset();
  without_tts.tts_offset_ms = 0;
  EXPECT_EQ(error_of(run(with_tts)).code, proto::ErrorCode::kSourceUnavailable);
  EXPECT_EQ(error_of(run(without_tts)).code, proto::ErrorCode::kSourceUnavailable);
}

TEST_F(AnalyzeTest, TheOneShotDaemonAnswersAnalyzeOnceAndEnds) {
  const json reply = serve_once({
      {"cmd", "analyze"},
      {
          "args",
          {
              {"video", (dir() / "screens.avi").string()},
              {"tts-audio", (dir() / "narration.wav").string()},
              {"tts-offset-ms", std::to_string(kTtsOffsetMs)},
              {"out", (dir() / "sessions").string()},
          },
      },
      {"session", nullptr},
  });
  EXPECT_TRUE(reply.at("ok").get<bool>()) << reply.dump();
  EXPECT_EQ(reply.at("meta").at("session_id"), reply.at("data").at("session_id"));
}

TEST_F(AnalyzeTest, TheOneShotDaemonServesNothingButAnalyze) {
  const json reply =
      serve_once({{"cmd", "observe"}, {"args", json::object()}, {"session", nullptr}});
  EXPECT_EQ(reply.at("error").at("code"), "INVALID_ARGUMENT");
  EXPECT_EQ(reply.at("meta").at("command"), "observe");
}

}  // namespace
}  // namespace democue::daemon
