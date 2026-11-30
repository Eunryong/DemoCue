#include "democue/protocol/framing.h"

#include <sys/fcntl.h>
#include <sys/poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace democue::proto {

namespace {

constexpr std::size_t kChunkBytes = std::size_t{64} << 10U;

int poll_timeout_ms(const Deadline& deadline) {
  if (!deadline) {
    return -1;
  }
  const auto left =
      std::chrono::ceil<std::chrono::milliseconds>(*deadline - std::chrono::steady_clock::now());
  return static_cast<int>(std::clamp<std::chrono::milliseconds::rep>(left.count(), 0, INT_MAX));
}

// False when the deadline passes first. A poll error counts as ready so the following
// recv or send reports it.
bool ready(int fd, short events, const Deadline& deadline) {
  pollfd watched{.fd = fd, .events = events, .revents = 0};
  int n = ::poll(&watched, 1, poll_timeout_ms(deadline));
  while (n < 0 && errno == EINTR) {
    n = ::poll(&watched, 1, poll_timeout_ms(deadline));
  }
  return n != 0;
}

}  // namespace

// One request and one reply per connection (design.md 9.6), so bytes after the newline are
// discarded rather than kept for a next line.
std::variant<std::string, LineFailure> read_line(int fd, Deadline deadline) {
  std::string line;
  std::array<char, kChunkBytes> chunk{};
  while (true) {
    if (!ready(fd, POLLIN, deadline)) {
      return LineFailure::kTimedOut;
    }
    const auto n = ::recv(fd, chunk.data(), chunk.size(), MSG_DONTWAIT);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
      continue;
    }
    if (n <= 0) {
      return LineFailure::kClosed;
    }
    const std::string_view got(chunk.data(), static_cast<std::size_t>(n));
    const std::size_t newline = got.find('\n');
    line.append(got.substr(0, newline));
    if (line.size() > kMaxLineBytes) {
      return LineFailure::kTooLong;
    }
    if (newline != std::string_view::npos) {
      return line;
    }
  }
}

std::optional<LineFailure> write_line(int fd, std::string_view line, Deadline deadline) {
  // A send to a gone peer must not raise SIGPIPE: macOS has no MSG_NOSIGNAL and needs the socket
  // option, Linux has the send flag. macOS also ignores MSG_DONTWAIT on Unix sockets, so the fd
  // itself is made non-blocking: a large line must not block in send past the deadline once the
  // peer stops reading.
#ifdef SO_NOSIGPIPE
  const int on = 1;
  if (::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on) != 0) {
    return LineFailure::kClosed;
  }
  constexpr int kSendFlags = 0;
#else
  constexpr int kSendFlags = MSG_NOSIGNAL;
#endif
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): fcntl(2) is variadic
  const int flags = ::fcntl(fd, F_GETFL);
  if (flags < 0 ||
      ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {  // NOLINT: vararg, POSIX signed flags
    return LineFailure::kClosed;
  }
  std::string framed(line);
  framed.push_back('\n');
  std::string_view rest = framed;
  while (!rest.empty()) {
    if (!ready(fd, POLLOUT, deadline)) {
      return LineFailure::kTimedOut;
    }
    const auto n = ::send(fd, rest.data(), rest.size(), kSendFlags);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
      continue;
    }
    if (n < 0) {
      return LineFailure::kClosed;
    }
    rest.remove_prefix(static_cast<std::size_t>(n));
  }
  return std::nullopt;
}

}  // namespace democue::proto
