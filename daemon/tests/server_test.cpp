#include "server.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <thread>

#include "daemon.h"
#include "democue/protocol/framing.h"
#include "democue/protocol/runtime.h"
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
  void SetUp() override {
    fs::create_directories(runtime_.dir);
    constexpr double kSecondsPerScreen = 0.5;
    fakes::write_screens_video(dir_ / "screens.avi", kSecondsPerScreen);
    fakes::write_tone_bursts(dir_ / "narration.wav");
    const sockaddr_un address = address_of(runtime_.socket);
    const int listening = ::socket(AF_UNIX, SOCK_STREAM, 0);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
    ASSERT_EQ(::bind(listening, reinterpret_cast<const sockaddr*>(&address), sizeof address), 0);
    ASSERT_EQ(::listen(listening, SOMAXCONN), 0);
    lock_.reset(::open(runtime_.lock.c_str(), O_RDWR | O_CREAT, 0600));  // NOLINT: open(2) vararg
    daemon_ = std::make_unique<Daemon>(
        Models{.files = model_files(dir_ / "models"), .load = fakes::load_fake_engines}, runtime_);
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

  // One request over a new connection, as democue sends it.
  [[nodiscard]] json ask(const std::string& line) const {
    const sockaddr_un address = address_of(runtime_.socket);
    const proto::UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
      return nullptr;
    }
    EXPECT_EQ(proto::write_line(fd.get(), line, std::nullopt), std::nullopt);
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

 private:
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

}  // namespace
}  // namespace democue::daemon
