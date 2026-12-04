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
#include <semaphore>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "democue/engine.h"
#include "democue/ocr.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"
#include "democue/protocol/time.h"
#include "democue_test/fake_picture.h"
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
constexpr double kSpeed = 8;  // the inputs play in a fraction of a second
// Long enough that each screen settles even when T2 drops frames under ctest -j 18.
constexpr double kSecondsPerScreen = 2;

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
        .model_dir = std::nullopt,
        .lang = proto::Lang::kKo,
    };
  }

  std::variant<Started, proto::Error> start(const proto::StartArgs& start_args,
                                            const LoadEngines& load = fakes::load_fake_engines) {
    auto log_dir = create_log_dir(start_args.out, proto::WallTime{}, "s");
    if (auto* error = std::get_if<proto::Error>(&log_dir)) {
      return *error;
    }
    const Models models{.files = model_files(dir_ / "models"), .load = load};
    return start_session(start_args, std::get<fs::path>(log_dir), models, runtime_,
                         steady_clock::now() + kNever);
  }

  [[nodiscard]] std::optional<proto::SessionRecord> last_record() const {
    return std::get<std::optional<proto::SessionRecord>>(
        proto::find_session(runtime_.registry, {}));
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
  // The log root keeps its own list, which outlives the runtime directory (report reads it).
  const auto listed = std::get<std::optional<proto::SessionRecord>>(
      proto::find_session(args().out / proto::kSessionsFile, session->id));
  EXPECT_EQ(listed.value_or(proto::SessionRecord{}).log_dir, log_dir);

  const proto::Reply stopped = stop_session(*session, kNever);
  ASSERT_TRUE(std::holds_alternative<nlohmann::ordered_json>(stopped));
  const auto& stop_data = std::get<nlohmann::ordered_json>(stopped);
  EXPECT_TRUE(democue::test::matches_schema(democue::test::load_schema("stop.json"), stop_data));
  EXPECT_TRUE(stop_data.at("report_ready").get<bool>());
  // At real time under load a scene or its OCR may be dropped (design.md 9.3); the counts are
  // the store's, so they cover at least scene 0 that start waited for.
  EXPECT_GE(stop_data.at("counts").at("scenes").get<int>(), 1);
  EXPECT_TRUE(fs::exists(log_dir / "summary.json"));
}

TEST_F(SessionTest, ATakenLogDirNameGetsASuffix) {
  const proto::WallTime now{std::chrono::milliseconds{1'764'493'200'000}};
  std::vector<std::string> names;
  names.reserve(3);
  for (int i = 0; i < 3; ++i) {
    names.push_back(
        std::get<fs::path>(create_log_dir(dir() / "out", now, "s")).filename().string());
  }
  EXPECT_EQ(names, (std::vector<std::string>{"s-20251130-090000", "s-20251130-090000-2",
                                             "s-20251130-090000-3"}));
}

TEST_F(SessionTest, AnOutUnderAFileIsAnEngineError) {
  std::ofstream(dir() / "file") << "x";
  const auto made = create_log_dir(dir() / "file" / "sessions", proto::WallTime{}, "s");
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

// --model-dir replaces the daemon's default directory for this start only.
TEST_F(SessionTest, StartLoadsTheModelsOfItsModelDirectory) {
  const fs::path given = dir() / "other-models";
  fs::create_directories(given);
  std::ofstream(given / fakes::kFailLoadMarker) << "";
  proto::StartArgs with_dir = args();
  with_dir.model_dir = given;
  const auto result = start(with_dir);
  ASSERT_EQ(error_code(result), proto::ErrorCode::kModelLoadFailed);
  EXPECT_EQ(std::get<proto::Error>(result).details.at("path"), given.string());
}

// --lang reaches the loader as whisper's language code.
TEST_F(SessionTest, StartLoadsWhisperInItsLanguage) {
  std::vector<std::string> heard;
  const LoadEngines recording = [&heard](const ModelFiles& files, const std::string& language) {
    heard.push_back(language);
    return fakes::load_fake_engines(files, language);
  };
  proto::StartArgs english = args();
  english.lang = proto::Lang::kEn;
  ASSERT_TRUE(std::holds_alternative<Started>(start(args(), recording)));
  ASSERT_TRUE(std::holds_alternative<Started>(start(english, recording)));
  EXPECT_EQ(heard, (std::vector<std::string>{"ko", "en"}));
}

// Holds each recognition until the test opens it, then reads nothing or throws.
class GatedOcr final : public OcrEngine {
 public:
  explicit GatedOcr(bool fail) : fail_(fail) {}
  std::vector<Quad> detect(const cv::Mat& /*bgr*/) override {
    constexpr float kSide = 9;
    return {
        Quad{
            cv::Point2f{0, 0},
            cv::Point2f{kSide, 0},
            cv::Point2f{kSide, kSide},
            cv::Point2f{0, kSide},
        },
    };
  }
  std::vector<OcrBlock> recognize(const cv::Mat& /*bgr*/,
                                  const std::vector<Quad>& /*boxes*/) override {
    entered_.release();
    gate_.acquire();
    gate_.release();
    if (fail_) {
      throw std::runtime_error("ocr failed");
    }
    return {};
  }
  void wait_until_entered() { entered_.acquire(); }
  void open() { gate_.release(); }

 private:
  bool fail_;
  std::counting_semaphore<> entered_{0};
  std::binary_semaphore gate_{0};
};

LoadEngines gated(GatedOcr*& ocr, bool fail) {
  return [&ocr, fail](const ModelFiles& /*files*/, const std::string& /*language*/) {
    auto engine = std::make_unique<GatedOcr>(fail);
    ocr = engine.get();
    return Engines{
        .ocr = std::move(engine),
        .picture = std::make_unique<test::FakePictureEncoder>(),
        .transcribe = std::nullopt,
        .tag_morphs = std::nullopt,
    };
  };
}

const nlohmann::ordered_json& data_of(const proto::Reply& reply) {
  EXPECT_TRUE(std::holds_alternative<nlohmann::ordered_json>(reply));
  return std::get<nlohmann::ordered_json>(reply);
}

TEST_F(SessionTest, AStopThatCannotDrainIsNotReadyAndALaterStopFinishes) {
  GatedOcr* ocr = nullptr;
  auto result = start(args(), gated(ocr, false));
  ASSERT_TRUE(std::holds_alternative<Started>(result));
  Session& session = *std::get<Started>(result).session;
  ocr->wait_until_entered();
  const proto::Reply early = stop_session(session, std::chrono::milliseconds{0});
  EXPECT_TRUE(
      democue::test::matches_schema(democue::test::load_schema("stop.json"), data_of(early)));
  EXPECT_FALSE(data_of(early).at("report_ready").get<bool>());
  EXPECT_FALSE(fs::exists(session.log_dir / "summary.json"));
  ocr->open();
  EXPECT_TRUE(data_of(stop_session(session, kNever)).at("report_ready").get<bool>());
  EXPECT_TRUE(fs::exists(session.log_dir / "summary.json"));
}

TEST_F(SessionTest, AWorkerErrorMakesStopAnEngineError) {
  GatedOcr* ocr = nullptr;
  auto result = start(args(), gated(ocr, true));
  ASSERT_TRUE(std::holds_alternative<Started>(result));
  ocr->wait_until_entered();
  ocr->open();
  const proto::Reply stopped = stop_session(*std::get<Started>(result).session, kNever);
  ASSERT_TRUE(std::holds_alternative<proto::Error>(stopped));
  EXPECT_EQ(std::get<proto::Error>(stopped).code, proto::ErrorCode::kEngineError);
  EXPECT_EQ(std::get<proto::Error>(stopped).message, "ocr failed");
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
  // kKiwiDir is unpacked from Kiwi's release archive.
  EXPECT_TRUE(std::ranges::any_of(fetched, [](const std::string& file) {
    return file.starts_with("kiwi_model_") && file.ends_with(".tgz");
  }));
}

// $DEMOCUE_MODEL_DIR first, then an installed democued's share/democue/models, then the source
// tree's models/ the build recorded.
TEST(ModelFilesTest, TheDefaultDirectoryIsTheEnvironmentThenTheInstallThenTheBuild) {
  const fs::path prefix = democue::test::unique_temp_path("prefix");
  const fs::path bin = prefix / "bin";
  fs::create_directories(bin);
  EXPECT_EQ(default_model_dir(nullptr, bin, "/src/models"), fs::path("/src/models"));
  EXPECT_EQ(default_model_dir("", bin, "/src/models"), fs::path("/src/models"));
  fs::create_directories(prefix / "share" / "democue" / "models");
  EXPECT_EQ(default_model_dir(nullptr, bin, "/src/models"),
            prefix / "share" / "democue" / "models");
  EXPECT_EQ(default_model_dir("/env/models", bin, "/src/models"), fs::path("/env/models"));
  fs::remove_all(prefix);
}

}  // namespace
}  // namespace democue::daemon
