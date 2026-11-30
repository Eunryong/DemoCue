#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "cli_run.h"
#include "democue_test/cli.h"
#include "fake_engines.h"

// democue analyze from fake-bin/, which spawns the test daemon beside it one-shot (fake engines,
// no models).
namespace democue::daemon {
namespace {

namespace fs = std::filesystem;
using democue::test::error_code;
using democue::test::Printed;

class AnalyzeEndToEndTest : public democue::test::CliTest {
 protected:
  void SetUp() override {
    CliTest::SetUp();
    constexpr double kSecondsPerScreen = 1;
    fakes::write_screens_video(base() / "screens.avi", kSecondsPerScreen);
    fakes::write_tone_bursts(base() / "narration.wav");
    std::ofstream(base() / "script.txt") << "도착했어요\n";
  }

  [[nodiscard]] Printed analyze(const std::string& video = "screens.avi") const {
    return democue({
        "analyze",
        "--video",
        (base() / video).string(),
        "--tts-audio",
        (base() / "narration.wav").string(),
        "--tts-offset-ms",
        "200",
        "--script-file",
        (base() / "script.txt").string(),
        "--out",
        (base() / "sessions").string(),
        "--include-ok",
    });
  }
};

TEST_F(AnalyzeEndToEndTest, AnalyzePrintsItsReportAndReportFindsItAfterwards) {
  const Printed analyzed = analyze();
  ASSERT_EQ(analyzed.exit_code, 0) << analyzed.envelope.dump();
  const auto& data = analyzed.envelope.at("data");
  EXPECT_EQ(data.at("processing").at("dropped_total"), 0);
  const std::string id = data.at("session_id");
  EXPECT_EQ(analyzed.envelope.at("meta").at("session_id"), id);

  const Printed reported =
      democue({"report", "--session", id, "--include-ok", "--out", (base() / "sessions").string()});
  ASSERT_EQ(reported.exit_code, 0) << reported.envelope.dump();
  EXPECT_EQ(reported.envelope.at("data").at("items"), data.at("items"));
  EXPECT_EQ(reported.envelope.at("data").at("input"), data.at("input"));
}

TEST_F(AnalyzeEndToEndTest, AMissingVideoIsInvalidArgument) {
  const Printed r = analyze("missing.avi");
  EXPECT_EQ(r.exit_code, 2);
  EXPECT_EQ(error_code(r), "INVALID_ARGUMENT");
  EXPECT_EQ(r.envelope.at("error").at("details").at("flag"), "--video");
}

TEST_F(AnalyzeEndToEndTest, AModelThatFailsToLoadIsModelLoadFailed) {
  fs::create_directories(runtime().dir / "models");
  std::ofstream(runtime().dir / "models" / fakes::kFailLoadMarker) << "";
  const Printed r = analyze();
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "MODEL_LOAD_FAILED");
}

TEST_F(AnalyzeEndToEndTest, AnUndecodableVideoIsSourceUnavailable) {
  std::ofstream(base() / "broken.avi") << "not a video";
  const Printed r = analyze("broken.avi");
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "SOURCE_UNAVAILABLE");
}

}  // namespace
}  // namespace democue::daemon
