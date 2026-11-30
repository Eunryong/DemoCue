#include "democue/protocol/runtime.h"

#include <gtest/gtest.h>
#include <sys/un.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "democue/protocol/errors.h"
#include "democue/protocol/time.h"
#include "democue_test/temp_path.h"

namespace {

namespace fs = std::filesystem;
namespace proto = democue::proto;

void set_env(const char* name, const fs::path& value) {
  ::setenv(name, value.c_str(), 1);  // NOLINT(concurrency-mt-unsafe,misc-include-cleaner): 1 thread
}

class RuntimeTest : public testing::Test {
 protected:
  void SetUp() override {
    fs::create_directories(base_);
    set_env("XDG_RUNTIME_DIR", base_);
  }
  void TearDown() override { fs::remove_all(base_); }

  [[nodiscard]] const fs::path& base() const { return base_; }

  static proto::RuntimeDir open() {
    auto runtime = proto::runtime_dir();
    EXPECT_TRUE(std::holds_alternative<proto::RuntimeDir>(runtime));
    return std::get<proto::RuntimeDir>(std::move(runtime));
  }

 private:
  fs::path base_ = democue::test::short_temp_path();
};

bool owner_only(const fs::path& path) {
  return (fs::status(path).permissions() & (fs::perms::group_all | fs::perms::others_all)) ==
         fs::perms::none;
}

std::optional<proto::ErrorCode> error_of(const std::variant<proto::RuntimeDir, proto::Error>& r) {
  const auto* error = std::get_if<proto::Error>(&r);
  return error != nullptr ? std::optional(error->code) : std::nullopt;
}

TEST_F(RuntimeTest, LivesInXdgRuntimeDirOwnerOnly) {
  const proto::RuntimeDir runtime = open();
  EXPECT_EQ(runtime.dir, base() / "democue");
  EXPECT_EQ(fs::status(runtime.dir).permissions(), fs::perms::owner_all);
  for (const fs::path& file :
       {runtime.socket, runtime.lock, runtime.registry, runtime.daemon_log}) {
    EXPECT_EQ(file.parent_path(), runtime.dir);
  }
}

TEST_F(RuntimeTest, FallsBackToTmpdir) {
  ::unsetenv("XDG_RUNTIME_DIR");  // NOLINT(concurrency-mt-unsafe,misc-include-cleaner): one thread
  set_env("TMPDIR", base());
  EXPECT_EQ(open().dir, base() / "democue");
}

TEST_F(RuntimeTest, OpeningTwiceIsTheSameDirectory) { EXPECT_EQ(open().dir, open().dir); }

TEST_F(RuntimeTest, ADirectoryOthersCanEnterIsRefused) {
  fs::create_directory(base() / "democue");
  fs::permissions(base() / "democue",
                  fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec);
  EXPECT_EQ(error_of(proto::runtime_dir()), proto::ErrorCode::kEngineError);
}

TEST_F(RuntimeTest, ASymlinkIsRefused) {
  fs::create_directory(base() / "elsewhere", base());
  fs::permissions(base() / "elsewhere", fs::perms::owner_all);
  fs::create_directory_symlink(base() / "elsewhere", base() / "democue");
  EXPECT_EQ(error_of(proto::runtime_dir()), proto::ErrorCode::kEngineError);
}

// sun_path holds 103 bytes and a NUL on macOS.
TEST_F(RuntimeTest, SocketPathMustFitSunPath) {
  const std::size_t limit = sizeof(sockaddr_un::sun_path) - 1;
  const std::string tail = "/democue/democued.sock";
  const fs::path fits = base() / std::string(limit - base().native().size() - 1 - tail.size(), 'p');
  const fs::path over = fits.native() + "p";
  fs::create_directories(fits);
  fs::create_directories(over);

  set_env("XDG_RUNTIME_DIR", fits);
  EXPECT_EQ(open().socket.native().size(), limit);
  set_env("XDG_RUNTIME_DIR", over);
  EXPECT_EQ(error_of(proto::runtime_dir()), proto::ErrorCode::kEngineError);
  EXPECT_FALSE(fs::exists(over / "democue"));
}

constexpr std::int64_t kPid = 4242;
constexpr std::int64_t kStartedEpochMs = 1795865410000;  // 2026-11-28T11:30:10.000Z

proto::SessionRecord record(const std::string& id) {
  return {
      .session_id = id,
      .log_dir = "/Users/me/sessions/" + id,
      .pid = kPid,
      .started = proto::WallTime{std::chrono::milliseconds{kStartedEpochMs}},
  };
}

std::optional<std::string> found_id(const proto::RuntimeDir& runtime,
                                    const std::optional<std::string>& id) {
  auto found = proto::find_session(runtime.registry, id);
  EXPECT_TRUE(std::holds_alternative<std::optional<proto::SessionRecord>>(found));
  const auto* record = std::get_if<std::optional<proto::SessionRecord>>(&found);
  return record != nullptr && record->has_value() ? std::optional((*record)->session_id)
                                                  : std::nullopt;
}

TEST_F(RuntimeTest, LockPidIsWhatTheDaemonWrote) {
  const proto::RuntimeDir runtime = open();
  EXPECT_EQ(proto::lock_pid(runtime), std::nullopt);
  std::ofstream(runtime.lock) << "";
  EXPECT_EQ(proto::lock_pid(runtime), std::nullopt);
  std::ofstream(runtime.lock) << kPid << '\n';
  EXPECT_EQ(proto::lock_pid(runtime), kPid);
}

TEST_F(RuntimeTest, NoRegistryMeansNoSession) {
  EXPECT_EQ(found_id(open(), std::nullopt), std::nullopt);
}

TEST_F(RuntimeTest, RegistryFindsTheLastSessionOrOneById) {
  const proto::RuntimeDir runtime = open();
  EXPECT_EQ(proto::append_session(runtime.registry, record("s-20261130-091500")), std::nullopt);
  EXPECT_EQ(proto::append_session(runtime.registry, record("s-20261130-101500")), std::nullopt);
  EXPECT_EQ(found_id(runtime, std::nullopt), "s-20261130-101500");
  EXPECT_EQ(found_id(runtime, "s-20261130-091500"), "s-20261130-091500");
  EXPECT_EQ(found_id(runtime, "s-20261130-111500"), std::nullopt);
  EXPECT_TRUE(owner_only(runtime.registry));
}

TEST_F(RuntimeTest, RegistryRecordRoundTrips) {
  const proto::RuntimeDir runtime = open();
  ASSERT_EQ(proto::append_session(runtime.registry, record("s-1")), std::nullopt);
  const auto found =
      std::get<std::optional<proto::SessionRecord>>(proto::find_session(runtime.registry, "s-1"));
  ASSERT_TRUE(found.has_value());
  const proto::SessionRecord got = found.value_or(proto::SessionRecord{});
  EXPECT_EQ(got.log_dir, record("s-1").log_dir);
  EXPECT_EQ(got.pid, kPid);
  EXPECT_EQ(got.started, record("s-1").started);
}

TEST_F(RuntimeTest, AMalformedRegistryLineIsAnError) {
  const proto::RuntimeDir runtime = open();
  ASSERT_EQ(proto::append_session(runtime.registry, record("s-1")), std::nullopt);
  std::ofstream(runtime.registry, std::ios::app) << "{\"event\":\"start\"}\n";
  const auto found = proto::find_session(runtime.registry, std::nullopt);
  ASSERT_TRUE(std::holds_alternative<proto::Error>(found));
  EXPECT_EQ(std::get<proto::Error>(found).code, proto::ErrorCode::kEngineError);
}

// The running test binary's sibling of its own name is itself.
TEST(SiblingExecutableTest, IsInTheRunningExecutablesDirectory) {
  const fs::path self = proto::sibling_executable("democue_protocol_tests");
  EXPECT_TRUE(self.is_absolute());
  EXPECT_TRUE(fs::is_regular_file(self)) << self;
  EXPECT_EQ(proto::sibling_executable("democued").parent_path(), self.parent_path());
}

}  // namespace
