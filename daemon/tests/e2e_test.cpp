#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "democue/protocol/framing.h"
#include "democue/protocol/runtime.h"
#include "democue_test/cli.h"
#include "democue_test/temp_path.h"
#include "fake_engines.h"

// The real democue from fake-bin/, which spawns the test daemon beside it (fake engines, no
// models).
namespace democue::daemon {
namespace {

namespace fs = std::filesystem;
using democue::test::Printed;
using std::chrono::steady_clock;

constexpr std::chrono::seconds kNever{30};

// kill(2), pid_t and SIGKILL come from <csignal>, which the check maps to private headers.
// NOLINTBEGIN(misc-include-cleaner)
bool alive(std::int64_t pid) { return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM; }

void kill_hard(std::int64_t pid) { ASSERT_EQ(::kill(static_cast<pid_t>(pid), SIGKILL), 0); }
// NOLINTEND(misc-include-cleaner)

class EndToEndTest : public testing::Test {
 protected:
  void SetUp() override {
    fs::create_directories(base_);
    // NOLINTNEXTLINE(concurrency-mt-unsafe,misc-include-cleaner): set before any thread starts
    ::setenv("XDG_RUNTIME_DIR", base_.c_str(), 1);
    runtime_ = std::get<proto::RuntimeDir>(proto::runtime_dir());
    // Long enough that each screen settles and is read even when a loaded machine drops frames.
    constexpr double kSecondsPerScreen = 2;
    fakes::write_screens_video(base_ / "screens.avi", kSecondsPerScreen);
    fakes::write_tone_bursts(base_ / "narration.wav");
  }
  // Leaves no daemon behind: stops a running one and waits for it to exit.
  void TearDown() override {
    if (const auto pid = proto::lock_pid(runtime_); pid && alive(*pid)) {
      EXPECT_TRUE(democue({"stop"}).envelope.is_object());
      wait_exit(*pid);
    }
    fs::remove_all(base_);
  }

  [[nodiscard]] Printed democue(const std::vector<std::string>& args) const {
    return democue::test::run_democue(DEMOCUE_FAKE_BIN "/democue", args, base_);
  }
  [[nodiscard]] Printed start(const std::string& video = "screens.avi",
                              const std::string& speed = "8") const {
    return democue({
        "start",
        "--video-kind",
        "file",
        "--video",
        (base_ / video).string(),
        "--speed",
        speed,
        "--audio-kind",
        "file",
        "--audio",
        (base_ / "narration.wav").string(),
        "--out",
        (base_ / "sessions").string(),
    });
  }
  static void wait_exit(std::int64_t pid) {
    const auto deadline = steady_clock::now() + kNever;
    while (alive(pid) && steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    EXPECT_FALSE(alive(pid)) << pid;
  }
  [[nodiscard]] const proto::RuntimeDir& runtime() const { return runtime_; }

 private:
  fs::path base_ = democue::test::short_temp_path();
  proto::RuntimeDir runtime_;
};

std::string code(const Printed& r) { return r.envelope.at("error").at("code"); }

TEST_F(EndToEndTest, StartSpawnsTheDaemonAndStopEndsIt) {
  const Printed started = start();
  ASSERT_EQ(started.exit_code, 0) << started.envelope.dump();
  const std::string id = started.envelope.at("data").at("session_id");
  EXPECT_EQ(started.envelope.at("meta").at("session_id"), id);
  EXPECT_TRUE(fs::exists(fs::path(started.envelope.at("data").at("log_dir")) / "session.json"));
  const auto pid = proto::lock_pid(runtime());
  ASSERT_TRUE(pid.has_value());

  const Printed stopped = democue({"stop"});
  EXPECT_EQ(stopped.exit_code, 0) << stopped.envelope.dump();
  EXPECT_TRUE(stopped.envelope.at("data").at("report_ready").get<bool>());
  // The socket goes before the stop reply, and the session has its summary: nothing runs.
  EXPECT_EQ(code(democue({"observe"})), "SESSION_NOT_STARTED");
  wait_exit(pid.value_or(0));
}

TEST_F(EndToEndTest, ObserveAnswersFromTheRunningSession) {
  const Printed started = start();
  ASSERT_EQ(started.exit_code, 0) << started.envelope.dump();
  const Printed now = democue({"observe", "--include-subtitles"});
  EXPECT_EQ(now.exit_code, 0) << now.envelope.dump();
  EXPECT_EQ(now.envelope.at("meta").at("session_id"), started.envelope.at("data").at("session_id"));
  EXPECT_GE(now.envelope.at("data").at("scene").at("scene_id").get<int>(), 0);
  const Printed later = democue({"observe", "--at", "s:3600000"});
  EXPECT_EQ(later.exit_code, 1);
  EXPECT_EQ(code(later), "RANGE_IN_FUTURE");
}

TEST_F(EndToEndTest, ASecondStartIsSessionAlreadyRunning) {
  const Printed first = start();
  ASSERT_EQ(first.exit_code, 0) << first.envelope.dump();
  const Printed second = start();
  EXPECT_EQ(second.exit_code, 1);
  EXPECT_EQ(code(second), "SESSION_ALREADY_RUNNING");
  EXPECT_EQ(second.envelope.at("error").at("details").at("session_id"),
            first.envelope.at("data").at("session_id"));
}

TEST_F(EndToEndTest, AStaleSocketFileDoesNotStopStart) {
  {
    const proto::UniqueFd stale(::socket(AF_UNIX, SOCK_STREAM, 0));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::ranges::copy(runtime().socket.native(), std::begin(address.sun_path));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
    ASSERT_EQ(::bind(stale.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address), 0);
  }  // closed: the file stays and refuses connections
  ASSERT_TRUE(fs::exists(runtime().socket));
  const Printed started = start();
  EXPECT_EQ(started.exit_code, 0) << started.envelope.dump();
}

TEST_F(EndToEndTest, ACrashedDaemonIsUnreachableAndANewStartRecovers) {
  ASSERT_EQ(start().exit_code, 0);
  const auto pid = proto::lock_pid(runtime());
  ASSERT_TRUE(pid.has_value());
  kill_hard(pid.value_or(0));
  wait_exit(pid.value_or(0));

  const Printed observed = democue({"observe"});
  EXPECT_EQ(observed.exit_code, 1);
  EXPECT_EQ(code(observed), "ENGINE_UNREACHABLE");
  EXPECT_TRUE(observed.envelope.at("error").at("retryable").get<bool>());
  EXPECT_EQ(start().exit_code, 0);
}

TEST_F(EndToEndTest, AMissingVideoIsSourceUnavailable) {
  const Printed r = start("missing.avi");
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(code(r), "SOURCE_UNAVAILABLE");
  EXPECT_TRUE(r.envelope.at("error").at("retryable").get<bool>());
}

TEST_F(EndToEndTest, AModelThatFailsToLoadIsModelLoadFailed) {
  fs::create_directories(runtime().dir / "models");
  std::ofstream(runtime().dir / "models" / fakes::kFailLoadMarker) << "";
  const Printed r = start();
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(code(r), "MODEL_LOAD_FAILED");
  EXPECT_EQ(r.envelope.at("error").at("details").at("path"), (runtime().dir / "models").string());
}

// Speed 2, not 8: real time drops frames when T2 falls behind, and at 8 a loaded debug build
// dropped 110 of 180 and left the last screen (출발) too few to settle, so it was never read.
TEST_F(EndToEndTest, WaitChangeAnswersSatisfiedOrTimedOutAndExitsZero) {
  ASSERT_EQ(start("screens.avi", "2").exit_code, 0);
  const Printed shown = democue({"wait-change", "--text-appears", "출발", "--timeout-ms", "20000"});
  EXPECT_EQ(shown.exit_code, 0) << shown.envelope.dump();
  ASSERT_TRUE(shown.envelope.at("data").at("satisfied").get<bool>()) << shown.envelope.dump();
  EXPECT_EQ(shown.envelope.at("data").at("matched").at("text"), "출발");
  const Printed absent =
      democue({"wait-change", "--text-appears", "없는 글자", "--timeout-ms", "10"});
  EXPECT_EQ(absent.exit_code, 0) << absent.envelope.dump();
  EXPECT_FALSE(absent.envelope.at("data").at("satisfied").get<bool>());
  EXPECT_TRUE(absent.envelope.at("data").at("last_observed").is_object());
}

TEST_F(EndToEndTest, ObserveAnswersWhileAWaitChangeProcessWaits) {
  ASSERT_EQ(start().exit_code, 0);
  auto waiting = std::async(std::launch::async, [this] {
    return democue({"wait-change", "--text-appears", "없는 글자", "--timeout-ms", "3000"});
  });
  const Printed observed = democue({"observe"});
  EXPECT_EQ(observed.exit_code, 0) << observed.envelope.dump();
  EXPECT_EQ(waiting.wait_for(std::chrono::seconds{0}), std::future_status::timeout);
  const Printed timed_out = waiting.get();
  EXPECT_EQ(timed_out.exit_code, 0) << timed_out.envelope.dump();
  EXPECT_FALSE(timed_out.envelope.at("data").at("satisfied").get<bool>());
}

TEST_F(EndToEndTest, WaitSpeechEndAnswersOnceTheNarrationHasEnded) {
  ASSERT_EQ(start().exit_code, 0);
  const Printed ended = democue({"wait-speech-end", "--timeout-ms", "20000"});
  EXPECT_EQ(ended.exit_code, 0) << ended.envelope.dump();
  EXPECT_TRUE(ended.envelope.at("data").at("ended").get<bool>());
  EXPECT_EQ(democue({"wait-speech-end", "--timeout-ms", "60001"}).exit_code, 2);
}

TEST_F(EndToEndTest, CheckAnswersAVerdictAndStopCountsTheChecks) {
  const Printed started = start();
  ASSERT_EQ(started.exit_code, 0);
  const Printed checked = democue({"check", "--text", "도착", "--start", "s:0", "--end", "s:1000"});
  EXPECT_EQ(checked.exit_code, 0) << checked.envelope.dump();
  EXPECT_EQ(checked.envelope.at("data").at("intent_id"), 1);
  const Printed backwards =
      democue({"check", "--text", "도착", "--start", "s:5000", "--end", "s:1000"});
  EXPECT_EQ(backwards.exit_code, 2);
  EXPECT_EQ(code(backwards), "INVALID_ARGUMENT");
  // The daemon answered: only it knows the session.
  EXPECT_EQ(backwards.envelope.at("meta").at("session_id"),
            started.envelope.at("data").at("session_id"));
  const Printed stopped = democue({"stop"});
  EXPECT_EQ(stopped.envelope.at("data").at("counts").at("checks"), 1);
}

}  // namespace
}  // namespace democue::daemon
