#include "server.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "daemon.h"
#include "democue/engine.h"
#include "democue/ocr.h"
#include "democue/protocol/framing.h"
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

sockaddr_un address_of(const fs::path& socket_path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::ranges::copy(socket_path.native(), std::begin(address.sun_path));
  return address;
}

// serve() on its own thread, over a socket bound the way democue binds it.
class ServerTest : public testing::Test {
 protected:
  explicit ServerTest(LoadEngines load = fakes::load_fake_engines) : load_(std::move(load)) {}

  void SetUp() override {
    fs::create_directories(runtime_.dir);
    // Long enough that each screen settles and is read even when a loaded machine drops frames.
    constexpr double kSecondsPerScreen = 2;
    fakes::write_screens_video(dir_ / "screens.avi", kSecondsPerScreen);
    fakes::write_tone_bursts(dir_ / "narration.wav");
    const sockaddr_un address = address_of(runtime_.socket);
    const int listening = ::socket(AF_UNIX, SOCK_STREAM, 0);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
    ASSERT_EQ(::bind(listening, reinterpret_cast<const sockaddr*>(&address), sizeof address), 0);
    ASSERT_EQ(::listen(listening, SOMAXCONN), 0);
    lock_.reset(::open(runtime_.lock.c_str(), O_RDWR | O_CREAT, 0600));  // NOLINT: open(2) vararg
    daemon_ = std::make_unique<Daemon>(Models{.files = model_files(dir_ / "models"), .load = load_},
                                       runtime_);
    server_ = std::thread(
        [this, listening] { exit_code_ = serve(listening, lock_.get(), runtime_, *daemon_); });
  }
  void TearDown() override {
    if (server_.joinable()) {
      EXPECT_TRUE(ask(R"({"cmd":"stop","args":{},"session":null})").is_object());
      server_.join();
    }
    daemon_.reset();
    fs::remove_all(dir_);
  }

  // A new connection that has sent `line`, as democue sends it; closed if connect failed.
  [[nodiscard]] proto::UniqueFd send(const std::string& line) const {
    const sockaddr_un address = address_of(runtime_.socket);
    proto::UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
      return proto::UniqueFd();
    }
    EXPECT_EQ(proto::write_line(fd.get(), line, std::nullopt), std::nullopt);
    return fd;
  }
  // One request over a new connection.
  [[nodiscard]] json ask(const std::string& line) const {
    const proto::UniqueFd fd = send(line);
    if (fd.get() < 0) {
      return nullptr;
    }
    const auto reply = proto::read_line(fd.get(), std::nullopt);
    const std::string printed = std::get<std::string>(reply) + '\n';
    EXPECT_TRUE(democue::test::valid_envelope(printed));
    return json::parse(printed);
  }
  [[nodiscard]] json start() const {
    const json args{
        {"video-kind", "file"},
        {"video", (dir_ / "screens.avi").string()},
        {"speed", "8"},
        {"audio-kind", "file"},
        {"audio", (dir_ / "narration.wav").string()},
        {"out", (dir_ / "sessions").string()},
    };
    return ask(json{{"cmd", "start"}, {"args", args}, {"session", nullptr}}.dump());
  }
  // The exit code once serve has returned.
  int wait_exit() {
    server_.join();
    return exit_code_;
  }
  [[nodiscard]] const proto::RuntimeDir& runtime() const { return runtime_; }
  [[nodiscard]] const Daemon& daemon() const { return *daemon_; }

 private:
  LoadEngines load_;
  fs::path dir_ = democue::test::short_temp_path();
  proto::RuntimeDir runtime_{
      .dir = dir_ / "run",
      .socket = dir_ / "run" / "democued.sock",
      .lock = dir_ / "run" / "democued.lock",
      .registry = dir_ / "run" / "sessions.jsonl",
      .daemon_log = dir_ / "run" / "democued.log",
  };
  proto::UniqueFd lock_;
  std::unique_ptr<Daemon> daemon_;
  int exit_code_ = -1;
  std::thread server_;
};

TEST_F(ServerTest, ServesEachConnectionAndEndsAfterStop) {
  const json started = start();
  ASSERT_TRUE(started.at("ok").get<bool>()) << started.dump();
  EXPECT_EQ(proto::lock_pid(runtime()), ::getpid());
  EXPECT_EQ(ask(R"({"cmd":"stop","args":{},"session":null})").at("ok"), true);
  EXPECT_EQ(wait_exit(), 0);
  EXPECT_FALSE(fs::exists(runtime().socket));
  EXPECT_TRUE(fs::exists(fs::path(started.at("data").at("log_dir")) / "summary.json"));
}

TEST_F(ServerTest, SigtermStopsTheSessionAsStopWould) {
  const json started = start();
  ASSERT_TRUE(started.at("ok").get<bool>()) << started.dump();
  ASSERT_EQ(std::raise(SIGTERM), 0);
  EXPECT_EQ(wait_exit(), 0);
  EXPECT_FALSE(fs::exists(runtime().socket));
  EXPECT_TRUE(fs::exists(fs::path(started.at("data").at("log_dir")) / "summary.json"));
}

// A detector that breaks with an exception other than std::runtime_error, as OpenCV and ONNX
// Runtime do.
class BrokenOcr final : public OcrEngine {
 public:
  std::vector<Quad> detect(const cv::Mat& /*bgr*/) override {
    throw std::logic_error("broken detector");
  }
  std::vector<OcrBlock> recognize(const cv::Mat& /*bgr*/,
                                  const std::vector<Quad>& /*boxes*/) override {
    return {};
  }
};

class BrokenOcrServerTest : public ServerTest {
 protected:
  BrokenOcrServerTest()
      : ServerTest([](const ModelFiles& /*files*/, const std::string& /*language*/) {
          return Engines{
              .ocr = std::make_unique<BrokenOcr>(),
              .picture = std::make_unique<test::FakePictureEncoder>(),
              .transcribe = std::nullopt,
              .tag_morphs = std::nullopt,
          };
        }) {}
};

// Any exception from the OCR warm-up is a model error (it used to escape the start request as an
// ENGINE_ERROR), and a failed start ends the daemon.
TEST_F(BrokenOcrServerTest, AnyWarmUpExceptionIsAModelErrorAndTheDaemonEnds) {
  const json started = start();
  EXPECT_EQ(wait_exit(), 0);
  ASSERT_FALSE(started.at("ok").get<bool>()) << started.dump();
  EXPECT_EQ(started.at("error").at("code"), "MODEL_LOAD_FAILED");
  EXPECT_EQ(started.at("error").at("message"), "broken detector");
  EXPECT_EQ(started.at("meta").at("command"), "start");
}

// Reads "도착했어요" on every keyframe, from the moment the test opens it.
class GatedOcr final : public OcrEngine {
 public:
  explicit GatedOcr(const std::atomic<bool>& open) : open_(open) {}
  std::vector<Quad> detect(const cv::Mat& /*bgr*/) override {
    constexpr float kSide = 40;
    return {
        Quad{
            cv::Point2f{0, 0},
            cv::Point2f{kSide, 0},
            cv::Point2f{kSide, kSide},
            cv::Point2f{0, kSide},
        },
    };
  }
  std::vector<OcrBlock> recognize(const cv::Mat& /*bgr*/, const std::vector<Quad>& boxes) override {
    constexpr float kConfidence = 0.9F;
    open_.wait(false);
    return {{.text = "도착했어요", .confidence = kConfidence, .box = boxes.at(0)}};
  }

 private:
  const std::atomic<bool>& open_;
};

class GatedOcrServerTest : public ServerTest {
 protected:
  GatedOcrServerTest()
      : ServerTest([this](const ModelFiles& /*files*/, const std::string& /*language*/) {
          return Engines{
              .ocr = std::make_unique<GatedOcr>(open_),
              .picture = std::make_unique<test::FakePictureEncoder>(),
              .transcribe = std::nullopt,
              .tag_morphs = std::nullopt,
          };
        }) {}
  void TearDown() override {
    open_ocr();  // the engine cannot stop while its OCR waits
    ServerTest::TearDown();
  }
  void open_ocr() {
    open_ = true;
    open_.notify_all();
  }
  // Returns once `done` holds, or after a time no passing test reaches.
  template <class Done>
  static void wait_until(Done done) {
    constexpr std::chrono::seconds kNever{30};
    const auto deadline = std::chrono::steady_clock::now() + kNever;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
  }
  // Returns once a request waits on the session's store.
  void wait_parked() const {
    wait_until([this] { return daemon().waiters() != 0; });
    ASSERT_EQ(daemon().waiters(), 1U);
  }
  // Returns once the accept loop has ended: it removes the socket before it finishes the session,
  // and a stop still draining has not answered, so has not removed it.
  void wait_loop_ended() const {
    wait_until([this] { return !fs::exists(runtime().socket); });
    ASSERT_FALSE(fs::exists(runtime().socket));
  }

 private:
  std::atomic<bool> open_{false};
};

constexpr const char* kObserve = R"({"cmd":"observe","args":{},"session":null})";

// design.md 12 stage 6: observe answers while wait-change waits.
TEST_F(GatedOcrServerTest, ObserveAnswersWhileWaitChangeWaits) {
  ASSERT_TRUE(start().at("ok").get<bool>());
  auto waiting = std::async(std::launch::async, [this] {
    return ask(R"({"cmd":"wait-change","args":{"text-appears":"도착","timeout-ms":"30000"},)"
               R"("session":null})");
  });
  wait_parked();
  const json observed = ask(kObserve);
  EXPECT_TRUE(observed.at("ok").get<bool>()) << observed.dump();
  EXPECT_EQ(waiting.wait_for(std::chrono::seconds{0}), std::future_status::timeout);
  open_ocr();
  const json arrived = waiting.get();
  ASSERT_TRUE(arrived.at("ok").get<bool>()) << arrived.dump();
  EXPECT_TRUE(arrived.at("data").at("satisfied").get<bool>());
  EXPECT_EQ(arrived.at("data").at("matched").at("text"), "도착했어요");
}

TEST_F(GatedOcrServerTest, AClientGoneDuringAWaitIsLoggedAndTheDaemonKeepsServing) {
  ASSERT_TRUE(start().at("ok").get<bool>());
  testing::internal::CaptureStderr();
  // Closed at once, as by a killed CLI.
  static_cast<void>(
      send(R"({"cmd":"wait-change","args":{"text-appears":"출발","timeout-ms":"30000"},)"
           R"("session":null})"));
  wait_parked();
  open_ocr();
  EXPECT_TRUE(ask(kObserve).at("ok").get<bool>());
  EXPECT_TRUE(ask(R"({"cmd":"stop","args":{},"session":null})").at("ok").get<bool>());
  EXPECT_EQ(wait_exit(), 0);
  const std::string log = testing::internal::GetCapturedStderr();
  EXPECT_NE(log.find(R"({"event":"client_gone","before":"reply","command":"wait-change"})"),
            std::string::npos)
      << log;
}

constexpr const char* kLongStop =
    R"({"cmd":"stop","args":{"drain-timeout-ms":"30000"},"session":null})";

// The stop's reply once the session has finished beside it, checked with what it wrote.
void expect_one_clean_stop(const json& stopped, const std::string& log) {
  ASSERT_TRUE(stopped.at("ok").get<bool>()) << stopped.dump();
  EXPECT_TRUE(stopped.at("data").at("report_ready").get<bool>());
  std::ifstream summary(fs::path(stopped.at("data").at("log_dir")) / "summary.json");
  EXPECT_TRUE(json::accept(summary));
  EXPECT_EQ(log.find("engine_error"), std::string::npos) << log;
}

// The accept loop ends once the stop has begun and finishes the session while the stop
// still drains: both stop the engine, and the stop still answers the one summary.
TEST_F(GatedOcrServerTest, AStopStillDrainingWhenTheLoopEndsAnswersTheSummary) {
  ASSERT_TRUE(start().at("ok").get<bool>());
  testing::internal::CaptureStderr();
  auto stopping = std::async(std::launch::async, [this] { return ask(kLongStop); });
  wait_loop_ended();
  open_ocr();
  const json stopped = stopping.get();
  EXPECT_EQ(wait_exit(), 0);
  expect_one_clean_stop(stopped, testing::internal::GetCapturedStderr());
}

TEST_F(GatedOcrServerTest, SigtermDuringAStopEndsTheDaemonWithThatStopsSummary) {
  ASSERT_TRUE(start().at("ok").get<bool>());
  testing::internal::CaptureStderr();
  auto stopping = std::async(std::launch::async, [this] { return ask(kLongStop); });
  wait_until([this] { return daemon().finished(); });
  ASSERT_EQ(std::raise(SIGTERM), 0);
  wait_loop_ended();
  open_ocr();
  const json stopped = stopping.get();
  EXPECT_EQ(wait_exit(), 0);
  expect_one_clean_stop(stopped, testing::internal::GetCapturedStderr());
}

}  // namespace
}  // namespace democue::daemon
