#include "session.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <optional>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/protocol/time.h"
#include "democue_test/schema.h"
#include "democue_test/temp_path.h"
#include "fake_engines.h"
#include "models.h"

namespace democue::daemon {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using std::chrono::steady_clock;

constexpr std::chrono::seconds kNever{30};
constexpr double kSpeed = 8;               // the inputs play in a fraction of a second
constexpr double kSecondsPerScreen = 0.5;  // past the 300 ms stability time

json read_json(const fs::path& file) {
  std::ifstream in(file);
  return json::parse(in);
}

std::string read_text(const fs::path& file) {
  std::ifstream in(file);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

class SessionTest : public testing::Test {
 protected:
  void SetUp() override {
    fs::create_directories(dir_);
    fakes::write_screens_video(dir_ / "screens.avi", kSecondsPerScreen);
    fakes::write_tone_bursts(dir_ / "narration.wav");
    std::ofstream(dir_ / "script.txt") << "도착했어요\n";
    fs::create_directories(runtime_.dir);
  }
  void TearDown() override { fs::remove_all(dir_); }

  [[nodiscard]] proto::StartArgs args() const {
    return {
        .video = dir_ / "screens.avi",
        .speed = kSpeed,
        .audio_kind = proto::AudioKind::kFile,
        .audio = dir_ / "narration.wav",
        .audio_offset_ms = 0,
        .script_file = dir_ / "script.txt",
        .out = dir_ / "sessions",
    };
  }

  std::variant<Started, proto::Error> start(const proto::StartArgs& start_args,
                                            const LoadEngines& load = fakes::load_fake_engines) {
    auto log_dir = create_log_dir(start_args.out, proto::WallTime{});
    if (auto* error = std::get_if<proto::Error>(&log_dir)) {
      return *error;
    }
    const Models models{.files = model_files(dir_ / "models"), .load = load};
    return start_session(start_args, std::get<fs::path>(log_dir), models, runtime_,
                         steady_clock::now() + kNever);
  }

  [[nodiscard]] std::optional<proto::SessionRecord> last_record() const {
    return std::get<std::optional<proto::SessionRecord>>(proto::find_session(runtime_, {}));
  }

  [[nodiscard]] const fs::path& dir() const { return dir_; }

 private:
  fs::path dir_ = democue::test::unique_temp_path("session");
  proto::RuntimeDir runtime_{
      .dir = dir_ / "run",
      .socket = dir_ / "run" / "democued.sock",
      .lock = dir_ / "run" / "democued.lock",
      .registry = dir_ / "run" / "sessions.jsonl",
      .daemon_log = dir_ / "run" / "democued.log",
  };
};

proto::ErrorCode error_code(const std::variant<Started, proto::Error>& result) {
  EXPECT_TRUE(std::holds_alternative<proto::Error>(result));
  return std::get<proto::Error>(result).code;
}

TEST_F(SessionTest, StartWritesTheSessionAndStopFinishesIt) {
  auto result = start(args());
  ASSERT_TRUE(std::holds_alternative<Started>(result));
  auto& [session, data] = std::get<Started>(result);
  EXPECT_TRUE(democue::test::matches_schema(democue::test::load_schema("start.json"), data));
  EXPECT_EQ(data.at("session_id"), "s-19700101-000000");
  EXPECT_EQ(data.at("video_info").at("width"), 320);
  EXPECT_EQ(data.at("models").at("asr"), std::string(kAsrFile));
  const fs::path log_dir = dir() / "sessions" / "s-19700101-000000";
  EXPECT_EQ(data.at("log_dir"), log_dir.string());

  const json written = read_json(log_dir / "session.json");
  EXPECT_EQ(written, (json{
                         {"session_id", "s-19700101-000000"},
                         {"started_at", data.at("started_at")},
                         {"speed", kSpeed},
                         {"video", args().video},
                         {"audio_kind", "file"},
                         {"audio", args().audio.value_or("")},
                         {"audio_offset_ms", 0},
                     }));
  EXPECT_EQ(read_text(log_dir / "script.txt"), "도착했어요\n");
  const proto::SessionRecord record = last_record().value_or(proto::SessionRecord{});
  EXPECT_EQ(record.session_id, session->id);
  EXPECT_EQ(record.log_dir, log_dir);
  EXPECT_EQ(proto::format_wall(record.started),
            data.at("started_at").at("wall").get<std::string>());
}

TEST_F(SessionTest, ATakenLogDirNameGetsASuffix) {
  const proto::WallTime now{std::chrono::milliseconds{1'764'493'200'000}};
  std::vector<std::string> names;
  names.reserve(3);
  for (int i = 0; i < 3; ++i) {
    names.push_back(std::get<fs::path>(create_log_dir(dir() / "out", now)).filename().string());
  }
  EXPECT_EQ(names, (std::vector<std::string>{"s-20251130-090000", "s-20251130-090000-2",
                                             "s-20251130-090000-3"}));
}

TEST_F(SessionTest, AnOutUnderAFileIsAnEngineError) {
  std::ofstream(dir() / "file") << "x";
  const auto made = create_log_dir(dir() / "file" / "sessions", proto::WallTime{});
  ASSERT_TRUE(std::holds_alternative<proto::Error>(made));
  EXPECT_EQ(std::get<proto::Error>(made).code, proto::ErrorCode::kEngineError);
}

TEST_F(SessionTest, AMissingVideoIsSourceUnavailableAndLeavesNoRecord) {
  proto::StartArgs missing = args();
  missing.video = dir() / "missing.mp4";
  EXPECT_EQ(error_code(start(missing)), proto::ErrorCode::kSourceUnavailable);
  EXPECT_EQ(last_record(), std::nullopt);
}

TEST_F(SessionTest, AModelThatFailsToLoadIsModelLoadFailedWithTheModelDir) {
  fs::create_directories(dir() / "models");
  std::ofstream(dir() / "models" / fakes::kFailLoadMarker) << "";
  const auto result = start(args());
  ASSERT_EQ(error_code(result), proto::ErrorCode::kModelLoadFailed);
  EXPECT_EQ(std::get<proto::Error>(result).details.at("path"), (dir() / "models").string());
}

TEST(ModelFilesTest, EveryModelStartLoadsIsFetchedByScriptsModelsTxt) {
  std::ifstream in(DEMOCUE_MODELS_TXT);
  std::vector<std::string> fetched;
  for (std::string line; std::getline(in, line);) {
    std::istringstream fields(line);
    std::string sha;
    std::string file;
    if (fields >> sha >> file && !sha.starts_with('#')) {
      fetched.push_back(file);
    }
  }
  for (const auto name : {kOcrDetFile, kOcrRecFile, kOcrDictFile, kAsrFile}) {
    EXPECT_NE(std::ranges::find(fetched, name), fetched.end()) << name;
  }
}

}  // namespace
}  // namespace democue::daemon
