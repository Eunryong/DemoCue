#include "democue/protocol/framing.h"

#include <gtest/gtest.h>
#include <sys/socket.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <thread>
#include <variant>

namespace {

namespace proto = democue::proto;

struct Pair {
  proto::UniqueFd a;
  proto::UniqueFd b;
};

Pair socket_pair() {
  std::array<int, 2> fds{};
  EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds.data()), 0);
  return {.a = proto::UniqueFd(fds.at(0)), .b = proto::UniqueFd(fds.at(1))};
}

// Far longer than a local socket needs, short enough to keep a timing-out test quick.
constexpr std::chrono::milliseconds kSoon{50};

proto::Deadline soon() { return std::chrono::steady_clock::now() + kSoon; }

TEST(FramingTest, ALineArrivesWithoutItsNewline) {
  const Pair pair = socket_pair();
  const std::string request = R"({"cmd":"observe","args":{},"session":null})";
  EXPECT_EQ(proto::write_line(pair.a.get(), request, soon()), std::nullopt);
  EXPECT_EQ(proto::read_line(pair.b.get(), soon()),
            (std::variant<std::string, proto::LineFailure>(request)));
}

TEST(FramingTest, NothingBeforeTheDeadlineTimesOut) {
  const Pair pair = socket_pair();
  const auto started = std::chrono::steady_clock::now();
  EXPECT_EQ(proto::read_line(pair.b.get(), started + std::chrono::milliseconds(30)),
            (std::variant<std::string, proto::LineFailure>(proto::LineFailure::kTimedOut)));
  EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(30));
}

TEST(FramingTest, APeerThatClosesMidLineIsClosed) {
  Pair pair = socket_pair();
  ASSERT_EQ(::send(pair.a.get(), "{\"ok\"", 5, 0), 5);
  pair.a.reset();
  EXPECT_EQ(proto::read_line(pair.b.get(), soon()),
            (std::variant<std::string, proto::LineFailure>(proto::LineFailure::kClosed)));
}

TEST(FramingTest, ALineOverTheCapIsTooLong) {
  Pair pair = socket_pair();
  std::optional<proto::LineFailure> written;
  std::thread writer([&] {
    written =
        proto::write_line(pair.a.get(), std::string(proto::kMaxLineBytes + 1, 'x'), std::nullopt);
  });
  EXPECT_EQ(proto::read_line(pair.b.get(), std::nullopt),
            (std::variant<std::string, proto::LineFailure>(proto::LineFailure::kTooLong)));
  pair.b.reset();  // the writer may still wait to send the rest of the line
  writer.join();
}

// A CLI killed while the daemon answers must not take the daemon down with SIGPIPE (design 9.6).
TEST(FramingTest, WritingToAGonePeerIsClosedNotSigpipe) {
  Pair pair = socket_pair();
  pair.b.reset();
  EXPECT_EQ(proto::write_line(pair.a.get(), "{}", soon()), proto::LineFailure::kClosed);
}

TEST(FramingTest, APeerThatNeverReadsTimesOutTheWriter) {
  const Pair pair = socket_pair();
  EXPECT_EQ(proto::write_line(pair.a.get(), std::string(proto::kMaxLineBytes, 'x'), soon()),
            proto::LineFailure::kTimedOut);
}

}  // namespace
