#pragma once

#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace democue::proto {

// Owns one file descriptor.
class UniqueFd {
 public:
  explicit UniqueFd(int fd = -1) : fd_(fd) {}
  UniqueFd(UniqueFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  UniqueFd& operator=(UniqueFd&& other) noexcept {
    reset(std::exchange(other.fd_, -1));
    return *this;
  }
  UniqueFd(const UniqueFd&) = delete;
  UniqueFd& operator=(const UniqueFd&) = delete;
  ~UniqueFd() { reset(); }

  [[nodiscard]] int get() const { return fd_; }
  void reset(int fd = -1) {
    if (fd_ >= 0) {
      ::close(fd_);
    }
    fd_ = fd;
  }

 private:
  int fd_;
};

// A line longer than this is a broken peer, not a reply: a report page is far smaller.
inline constexpr std::size_t kMaxLineBytes = std::size_t{16} << 20U;

// nullopt waits without limit (analyze runs as long as the video takes).
using Deadline = std::optional<std::chrono::steady_clock::time_point>;

enum class LineFailure : std::uint8_t { kClosed, kTimedOut, kTooLong };

// One '\n'-terminated line from a socket, without the newline.
std::variant<std::string, LineFailure> read_line(int fd, Deadline deadline);

// Writes `line` and '\n'. A peer that has gone is kClosed, never SIGPIPE.
std::optional<LineFailure> write_line(int fd, std::string_view line, Deadline deadline);

}  // namespace democue::proto
