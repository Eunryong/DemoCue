#include <crt_externs.h>
#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/spawn.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/framing.h"
#include "democue/protocol/runtime.h"
#include "democue_test/schema.h"
#include "democue_test/temp_path.h"

namespace {

namespace fs = std::filesystem;
namespace proto = democue::proto;
using nlohmann::json;

struct Printed {
  int exit_code;
  json envelope;
};

// Null-terminated pointers into `strings`, as posix_spawn takes argv and envp.
std::vector<char*> c_strings(std::vector<std::string>& strings) {
  std::vector<char*> out;
  out.reserve(strings.size() + 1);
  for (std::string& s : strings) {
    out.push_back(s.data());
  }
  out.push_back(nullptr);
  return out;
}

std::vector<std::string> environment_with(const fs::path& runtime_base) {
  std::vector<std::string> env{"XDG_RUNTIME_DIR=" + runtime_base.string()};
  for (char** e = *_NSGetEnviron(); *e != nullptr; e = std::next(e)) {
    if (!std::string_view(*e).starts_with("XDG_RUNTIME_DIR=")) {
      env.emplace_back(*e);
    }
  }
  return env;
}

std::string read_all(int fd) {
  constexpr std::size_t kChunkBytes = 4096;
  std::string text;
  std::array<char, kChunkBytes> chunk{};
  for (auto n = ::read(fd, chunk.data(), chunk.size()); n > 0;
       n = ::read(fd, chunk.data(), chunk.size())) {
    text.append(chunk.data(), static_cast<std::size_t>(n));
  }
  return text;
}

// Runs the real democue with XDG_RUNTIME_DIR=runtime_base and `input` on stdin.
Printed run(const std::vector<std::string>& args, const fs::path& runtime_base,
            const std::string& input) {
  std::array<int, 2> out{};
  std::array<int, 2> in{};
  EXPECT_EQ(::pipe(out.data()), 0);
  EXPECT_EQ(::pipe(in.data()), 0);
  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, out.at(1), STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, in.at(0), STDIN_FILENO);
  posix_spawn_file_actions_adddup2(&actions, STDERR_FILENO, STDERR_FILENO);
  // Only stdin, stdout and stderr reach the child, so stdin ends when the test closes its pipe.
  posix_spawnattr_t attributes{};
  posix_spawnattr_init(&attributes);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
  std::vector<std::string> argv{DEMOCUE};
  argv.insert(argv.end(), args.begin(), args.end());
  std::vector<std::string> env = environment_with(runtime_base);
  pid_t pid = 0;  // NOLINT(misc-include-cleaner): pid_t lives in a private Darwin header
  EXPECT_EQ(posix_spawn(&pid, DEMOCUE, &actions, &attributes, c_strings(argv).data(),
                        c_strings(env).data()),
            0);
  posix_spawnattr_destroy(&attributes);
  posix_spawn_file_actions_destroy(&actions);
  ::close(out.at(1));
  ::close(in.at(0));
  EXPECT_EQ(::write(in.at(1), input.data(), input.size()), std::ssize(input));
  ::close(in.at(1));
  const std::string printed = read_all(out.at(0));
  ::close(out.at(0));
  int status = 0;
  EXPECT_EQ(::waitpid(pid, &status, 0), pid);
  EXPECT_TRUE(democue::test::valid_envelope(printed));
  return {.exit_code = WEXITSTATUS(status), .envelope = json::parse(printed, nullptr, false)};
}

class CliTest : public testing::Test {
 protected:
  void SetUp() override {
    fs::create_directories(base_);
    // NOLINTNEXTLINE(concurrency-mt-unsafe,misc-include-cleaner): set before any thread starts
    ::setenv("XDG_RUNTIME_DIR", base_.c_str(), 1);
    runtime_ = std::get<proto::RuntimeDir>(proto::runtime_dir());
  }
  void TearDown() override { fs::remove_all(base_); }

  [[nodiscard]] Printed democue(const std::vector<std::string>& args,
                                const std::string& input = "") const {
    return run(args, base_, input);
  }
  [[nodiscard]] const proto::RuntimeDir& runtime() const { return runtime_; }
  [[nodiscard]] const fs::path& base() const { return base_; }

 private:
  fs::path base_ = democue::test::short_temp_path();
  proto::RuntimeDir runtime_;
};

std::string error_code(const Printed& r) { return r.envelope.at("error").at("code"); }

void expect_argument_error(const Printed& r, const std::string& command) {
  EXPECT_EQ(r.exit_code, 2) << command;
  EXPECT_EQ(error_code(r), "INVALID_ARGUMENT") << command;
  EXPECT_EQ(r.envelope.at("meta").at("command"), command);
  const auto& details = r.envelope.at("error").at("details");
  EXPECT_TRUE(details.contains("flag")) << command;
  EXPECT_TRUE(details.at("usage").get<std::string>().starts_with("democue " + command));
}

// Every command's argument errors exit 2 with a schema-valid INVALID_ARGUMENT envelope, without
// contacting a daemon (none listens here).
TEST_F(CliTest, ArgumentErrorsExitTwoForEveryCommand) {
  const std::vector<std::pair<std::string, std::vector<std::string>>> cases{
      {"start", {"start", "--video-kind", "live", "--video", "cam", "--audio-kind", "loopback"}},
      {"stop", {"stop", "--drain-timeout-ms", "30001"}},
      {"observe", {"observe", "--max-blocks", "0"}},
      {"check", {"check", "--text", "a"}},
      {"wait-change", {"wait-change", "--timeout-ms", "10", "--stable", "--scene-change"}},
      {"wait-speech-end", {"wait-speech-end"}},
      {"report", {"report", "--types", "typo"}},
      {"analyze", {"analyze", "--tts-offset-ms", "5"}},
  };
  for (const auto& [command, args] : cases) {
    expect_argument_error(democue(args), command);
  }
}

TEST_F(CliTest, NoOrUnknownCommandExitsTwoWithoutACommand) {
  for (const auto& args : {std::vector<std::string>{}, std::vector<std::string>{"record"}}) {
    const Printed r = democue(args);
    EXPECT_EQ(r.exit_code, 2);
    EXPECT_EQ(r.envelope.at("meta").at("command"), nullptr);
  }
}

// design.md 8.1: --text-file - reads the narration from stdin; its length rule still applies.
TEST_F(CliTest, TextFileIsReadBeforeValidation) {
  constexpr int kMaxCharacters = 2000;  // design.md 8.5
  std::string long_text;
  for (int i = 0; i <= kMaxCharacters; ++i) {
    long_text += "가";
  }
  const Printed too_long = democue({"check", "--text-file", "-", "--start", "s:0"}, long_text);
  EXPECT_EQ(too_long.exit_code, 2);
  EXPECT_EQ(too_long.envelope.at("error").at("details").at("flag"), "--text");
  const Printed missing =
      democue({"check", "--text-file", (base() / "none.txt").string(), "--start", "s:0"});
  EXPECT_EQ(missing.exit_code, 2);
  EXPECT_EQ(missing.envelope.at("error").at("details").at("flag"), "--text-file");
}

enum class Answer : std::uint8_t { kReply, kHangUp, kNever };

// A daemon stand-in: answers one connection on the runtime socket as `answer` says.
class Listener {
 public:
  Listener(const fs::path& socket_path, Answer answer, std::string reply = "") {
    fs::remove(socket_path);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::ranges::copy(socket_path.native(), std::begin(address.sun_path));
    listening_.reset(::socket(AF_UNIX, SOCK_STREAM, 0));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
    const auto* name = reinterpret_cast<const sockaddr*>(&address);
    EXPECT_EQ(::bind(listening_.get(), name, sizeof address), 0);
    EXPECT_EQ(::listen(listening_.get(), 1), 0);
    thread_ = std::thread([this, answer, reply = std::move(reply)] {
      const proto::UniqueFd connection(::accept(listening_.get(), nullptr, nullptr));
      const auto line = proto::read_line(connection.get(), std::nullopt);
      request_ = std::holds_alternative<std::string>(line) ? std::get<std::string>(line) : "";
      if (answer == Answer::kReply) {
        EXPECT_EQ(proto::write_line(connection.get(), reply, std::nullopt), std::nullopt);
      } else if (answer == Answer::kNever) {
        proto::read_line(connection.get(), std::nullopt);  // until the CLI gives up and exits
      }
    });
  }
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;
  Listener(Listener&&) = delete;
  Listener& operator=(Listener&&) = delete;
  ~Listener() {
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  json request() {
    thread_.join();
    return json::parse(request_);
  }

 private:
  proto::UniqueFd listening_;
  std::string request_;
  std::thread thread_;
};

std::string canned(const proto::Reply& reply) {
  const proto::Meta meta{.command = "observe", .session_id = "s-1", .now_ms = 1200};
  return proto::envelope(meta, reply).dump();
}

TEST_F(CliTest, TheDaemonsReplyIsPrintedWithElapsedAndItsExitCode) {
  Listener daemon(runtime().socket, Answer::kReply,
                  canned(nlohmann::ordered_json{{"scene", nullptr}}));
  const Printed r = democue({"observe", "--at", "s:1000", "--include-subtitles"});
  EXPECT_EQ(r.exit_code, 0);
  EXPECT_EQ(r.envelope.at("meta").at("session_id"), "s-1");
  EXPECT_GE(r.envelope.at("meta").at("elapsed_ms").get<int>(), 0);
  EXPECT_EQ(daemon.request(), (json{
                                  {"cmd", "observe"},
                                  {"args", {{"at", "s:1000"}, {"include-subtitles", true}}},
                                  {"session", nullptr},
                              }));
}

TEST_F(CliTest, ADaemonErrorExitsOne) {
  const Listener daemon(
      runtime().socket, Answer::kReply,
      canned(proto::Error{.code = proto::ErrorCode::kRangeEvicted, .message = "old"}));
  const Printed r = democue({"observe", "--at", "s:0"});
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "RANGE_EVICTED");
}

// The daemon runs elsewhere and has no stdin: paths go absolute, --text-file goes as --text.
TEST_F(CliTest, PathsGoAbsoluteAndTextFileGoesAsText) {
  Listener start(runtime().socket, Answer::kReply, canned(nlohmann::ordered_json::object()));
  EXPECT_EQ(democue({"start", "--video-kind", "file", "--video", "demo.mp4", "--audio-kind",
                     "from_video", "--session", "s-2"})
                .exit_code,
            0);
  const json sent = start.request();
  EXPECT_EQ(sent.at("args").at("video"), (fs::current_path() / "demo.mp4").string());
  EXPECT_EQ(sent.at("args").at("out"), (fs::current_path() / "sessions").string());
  EXPECT_EQ(sent.at("session"), "s-2");

  Listener check(runtime().socket, Answer::kReply, canned(nlohmann::ordered_json::object()));
  EXPECT_EQ(democue({"check", "--text-file", "-", "--start", "s:0"}, "도착 후에는\n").exit_code, 0);
  EXPECT_EQ(check.request().at("args"), (json{{"start", "s:0"}, {"text", "도착 후에는"}}));
}

std::optional<std::int64_t> details_pid(const Printed& r) {
  const auto& details = r.envelope.at("error").at("details");
  return details.contains("pid") ? std::optional(details.at("pid").get<std::int64_t>())
                                 : std::nullopt;
}

TEST_F(CliTest, ADaemonThatHangsUpIsUnreachable) {
  const Listener daemon(runtime().socket, Answer::kHangUp);
  const Printed r = democue({"observe"});
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "ENGINE_UNREACHABLE");
  EXPECT_TRUE(r.envelope.at("error").at("retryable").get<bool>());
  EXPECT_EQ(details_pid(r), std::nullopt);
}

// A hung daemon is reported with its pid and never killed (synthesis.md change 5). observe's
// reply deadline is 5 s, so this test takes that long.
TEST_F(CliTest, ADaemonThatNeverRepliesIsUnreachableWithItsPid) {
  constexpr std::int64_t kPid = 4242;
  std::ofstream(runtime().lock) << kPid << '\n';
  const Listener daemon(runtime().socket, Answer::kNever);
  const auto started = std::chrono::steady_clock::now();
  const Printed r = democue({"observe"});
  EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::seconds(5));
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "ENGINE_UNREACHABLE");
  EXPECT_EQ(details_pid(r), kPid);
}

void record_session(const proto::RuntimeDir& runtime, const std::string& id,
                    const fs::path& log_dir, bool finished) {
  fs::create_directories(log_dir);
  if (finished) {
    std::ofstream(log_dir / "summary.json") << "{}\n";
  }
  const proto::SessionRecord record{
      .session_id = id,
      .log_dir = log_dir,
      .pid = 1,
      .started = proto::WallTime{},
  };
  EXPECT_EQ(proto::append_session(runtime, record), std::nullopt);
}

TEST_F(CliTest, NoDaemonAndNoSessionIsSessionNotStarted) {
  const Printed r = democue({"wait-speech-end", "--timeout-ms", "100"});
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "SESSION_NOT_STARTED");
  EXPECT_EQ(r.envelope.at("meta").at("command"), "wait-speech-end");
}

TEST_F(CliTest, NoDaemonAfterAFinishedSessionIsSessionNotStarted) {
  record_session(runtime(), "s-1", base() / "s-1", true);
  std::ofstream(runtime().socket) << "";  // a stale socket file nobody listens on
  EXPECT_EQ(error_code(democue({"observe"})), "SESSION_NOT_STARTED");
}

TEST_F(CliTest, NoDaemonForAnUnfinishedSessionIsUnreachable) {
  record_session(runtime(), "s-1", base() / "s-1", true);
  record_session(runtime(), "s-2", base() / "s-2", false);
  const Printed r = democue({"observe"});
  EXPECT_EQ(r.exit_code, 1);
  EXPECT_EQ(error_code(r), "ENGINE_UNREACHABLE");
  EXPECT_EQ(r.envelope.at("meta").at("session_id"), "s-2");
  EXPECT_EQ(r.envelope.at("error").at("details"),
            (json{{"session_id", "s-2"}, {"log_dir", (base() / "s-2").string()}}));
  EXPECT_EQ(error_code(democue({"observe", "--session", "s-1"})), "SESSION_NOT_STARTED");
}

}  // namespace
