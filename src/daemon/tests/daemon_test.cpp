#include "daemon.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "democue/engine.h"
#include "democue/ocr.h"
#include "democue/protocol/runtime.h"
#include "democue_test/fake_picture.h"
#include "democue_test/schema.h"
#include "democue_test/temp_path.h"
#include "fake_engines.h"
#include "models.h"
#include "session.h"

namespace democue::daemon {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using std::chrono::steady_clock;

constexpr std::chrono::seconds kNever{30};

proto::RuntimeDir runtime_in(const fs::path& dir) {
  return {
      .dir = dir,
      .socket = dir / "democued.sock",
      .lock = dir / "democued.lock",
      .registry = dir / "sessions.jsonl",
      .daemon_log = dir / "democued.log",
  };
}

class DaemonTest : public testing::Test {
 protected:
  void SetUp() override {
    fs::create_directories(dir_ / "run");
    // Long enough that each screen settles and is read even when a loaded machine drops frames.
    constexpr double kSecondsPerScreen = 2;
    fakes::write_screens_video(dir_ / "screens.avi", kSecondsPerScreen);
    fakes::write_tone_bursts(dir_ / "narration.wav");
  }
  void TearDown() override {
    daemon_.reset();  // finishes the session before its files go
    fs::remove_all(dir_);
  }

  void make_daemon(LoadEngines load = fakes::load_fake_engines) {
    daemon_ = std::make_unique<Daemon>(
        Models{.files = model_files(dir_ / "models"), .load = std::move(load)},
        runtime_in(dir_ / "run"));
  }
  Daemon& daemon() { return *daemon_; }
  [[nodiscard]] const fs::path& dir() const { return dir_; }

  // The reply to `line`, checked against the schemas as the CLI would print it.
  json reply_to(const std::string& line) {
    const std::string printed = daemon_->serve_line(line) + '\n';
    EXPECT_TRUE(democue::test::valid_envelope(printed));
    return json::parse(printed);
  }
  json serve(std::string_view cmd, const json& args = json::object(),
             const std::optional<std::string>& session = std::nullopt) {
    return reply_to(
        json{{"cmd", cmd}, {"args", args}, {"session", session ? json(*session) : json()}}.dump());
  }
  json start(std::string_view video = "screens.avi") {
    return serve("start", {
                              {"video-kind", "file"},
                              {"video", (dir_ / video).string()},
                              {"speed", "8"},
                              {"audio-kind", "file"},
                              {"audio", (dir_ / "narration.wav").string()},
                              {"out", (dir_ / "sessions").string()},
                          });
  }

 private:
  fs::path dir_ = democue::test::unique_temp_path("daemon");
  std::unique_ptr<Daemon> daemon_;
};

std::string code(const json& reply) { return reply.at("error").at("code"); }

TEST_F(DaemonTest, ALineThatIsNotARequestIsInvalidArgument) {
  make_daemon();
  const json garbage = reply_to("not a request");
  EXPECT_EQ(code(garbage), "INVALID_ARGUMENT");
  EXPECT_EQ(garbage.at("meta").at("command"), nullptr);
  const json bad_flag = serve("observe", {{"max-blocks", "0"}});
  EXPECT_EQ(code(bad_flag), "INVALID_ARGUMENT");
  EXPECT_EQ(bad_flag.at("meta").at("command"), "observe");
  EXPECT_FALSE(daemon().finished());
}

TEST_F(DaemonTest, BeforeStartEveryCommandIsSessionNotStarted) {
  make_daemon();
  for (const std::string_view cmd : {"stop", "observe", "wait-speech-end"}) {
    const json args = cmd == "wait-speech-end" ? json{{"timeout-ms", "10"}} : json::object();
    EXPECT_EQ(code(serve(cmd, args)), "SESSION_NOT_STARTED") << cmd;
  }
}

// analyze runs in a democued of its own (serve --conn-fd), never beside a live session.
TEST_F(DaemonTest, AnalyzeIsInvalidArgumentAndLeavesTheDaemonAsItWas) {
  make_daemon();
  const json analyzed = serve("analyze", {{"video", "/demo.mp4"}});
  EXPECT_EQ(code(analyzed), "INVALID_ARGUMENT");
  EXPECT_EQ(analyzed.at("meta").at("command"), "analyze");
  EXPECT_FALSE(daemon().finished());
  EXPECT_TRUE(start().at("ok").get<bool>());
}

TEST_F(DaemonTest, OneStartRunsTheSessionUntilStop) {
  make_daemon();
  const json started = start();
  ASSERT_TRUE(started.at("ok").get<bool>()) << started.dump();
  const std::string id = started.at("data").at("session_id");
  EXPECT_EQ(started.at("meta").at("session_id"), id);

  const json again = start();
  EXPECT_EQ(code(again), "SESSION_ALREADY_RUNNING");
  EXPECT_EQ(again.at("error").at("details").at("session_id"), id);
  const json other = serve("observe", json::object(), "s-other");
  EXPECT_EQ(code(other), "SESSION_NOT_STARTED");
  EXPECT_EQ(other.at("error").at("details").at("running_session_id"), id);
  EXPECT_FALSE(daemon().finished());

  const json stopped = serve("stop", json::object(), id);
  EXPECT_TRUE(stopped.at("ok").get<bool>()) << stopped.dump();
  EXPECT_EQ(stopped.at("meta").at("session_id"), id);
  EXPECT_TRUE(daemon().finished());
  EXPECT_EQ(code(serve("observe")), "SESSION_NOT_STARTED");
}

TEST_F(DaemonTest, AFailedStartEndsTheDaemon) {
  make_daemon();
  EXPECT_EQ(code(start("missing.avi")), "SOURCE_UNAVAILABLE");
  EXPECT_TRUE(daemon().finished());
}

// R-9: the agent's shell timeout kills a slow start and the agent runs stop. The stop cancels the
// start and ends the daemon; the session it was loading is stopped once it has been built.
TEST_F(DaemonTest, AStopWhileStartingCancelsTheSessionAndEndsTheDaemon) {
  std::binary_semaphore loading{0};
  std::binary_semaphore loaded{0};
  make_daemon([&](const ModelFiles& files, const std::string& language) {
    loading.release();
    loaded.acquire();
    return fakes::load_fake_engines(files, language);
  });
  json started;
  std::jthread starting([&] { started = start(); });
  loading.acquire();
  const json stopped = serve("stop");
  EXPECT_EQ(code(stopped), "SESSION_NOT_STARTED");
  EXPECT_TRUE(daemon().finished());
  loaded.release();
  starting.join();
  EXPECT_EQ(code(started), "ENGINE_UNREACHABLE");
  daemon().finish();
  const std::string id = stopped.at("error").at("details").at("session_id");
  EXPECT_TRUE(fs::exists(dir() / "sessions" / id / "summary.json"));
}

// Nothing ends a session but stop or a signal: once its inputs have ended it still answers.
TEST_F(DaemonTest, ASessionWhoseInputsEndedKeepsRunning) {
  constexpr std::int64_t kAfterTheInputsMs = 7000;  // the inputs are 6 s of media
  make_daemon();
  const json started = start();
  ASSERT_TRUE(started.at("ok").get<bool>()) << started.dump();
  const auto deadline = steady_clock::now() + kNever;
  json observed = serve("observe");
  while (observed.at("meta").at("now_ms").get<std::int64_t>() < kAfterTheInputsMs &&
         steady_clock::now() < deadline) {
    std::this_thread::yield();  // speed 8: under a second
    observed = serve("observe");
  }
  EXPECT_TRUE(observed.at("ok").get<bool>()) << observed.dump();
  EXPECT_FALSE(daemon().finished());
}

// Throws on its first recognition, once the test lets it.
class FailingOcr final : public OcrEngine {
 public:
  explicit FailingOcr(std::binary_semaphore& gate) : gate_(gate) {}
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
    gate_.acquire();
    throw std::runtime_error("ocr failed");
  }

 private:
  std::binary_semaphore& gate_;
};

TEST_F(DaemonTest, AWorkerErrorIsAnEngineErrorForQueriesAndStopStillEnds) {
  std::binary_semaphore gate{0};
  make_daemon([&gate](const ModelFiles& /*files*/, const std::string& /*language*/) {
    return Engines{
        .ocr = std::make_unique<FailingOcr>(gate),
        .picture = std::make_unique<test::FakePictureEncoder>(),
        .transcribe = std::nullopt,
        .tag_morphs = std::nullopt,
    };
  });
  ASSERT_TRUE(start().at("ok").get<bool>());
  gate.release();
  // observe answers until the store closes with the worker's error.
  const auto failed = [](const json& r) {
    return !r.at("ok").get<bool>() && r.at("error").at("message") == "ocr failed";
  };
  json reply = serve("observe");
  const auto deadline = steady_clock::now() + kNever;
  while (!failed(reply) && steady_clock::now() < deadline) {
    std::this_thread::yield();
    reply = serve("observe");
  }
  EXPECT_EQ(code(reply), "ENGINE_ERROR");
  EXPECT_EQ(reply.at("error").at("message"), "ocr failed");
  EXPECT_EQ(code(serve("stop")), "ENGINE_ERROR");
  EXPECT_TRUE(daemon().finished());
}

}  // namespace
}  // namespace democue::daemon
