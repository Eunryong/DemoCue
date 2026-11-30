#pragma once

#include <crt_externs.h>
#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "democue_test/schema.h"

namespace democue::test {

struct Printed {
  int exit_code;
  nlohmann::json envelope;
};

namespace cli_detail {

// Null-terminated pointers into `strings`, as posix_spawn takes argv and envp.
inline std::vector<char*> c_strings(std::vector<std::string>& strings) {
  std::vector<char*> out;
  out.reserve(strings.size() + 1);
  for (std::string& s : strings) {
    out.push_back(s.data());
  }
  out.push_back(nullptr);
  return out;
}

inline std::vector<std::string> environment_with(const std::filesystem::path& runtime_base) {
  std::vector<std::string> env{"XDG_RUNTIME_DIR=" + runtime_base.string()};
  for (char** e = *_NSGetEnviron(); *e != nullptr; e = std::next(e)) {
    if (!std::string_view(*e).starts_with("XDG_RUNTIME_DIR=")) {
      env.emplace_back(*e);
    }
  }
  return env;
}

inline std::string read_all(int fd) {
  constexpr std::size_t kChunkBytes = 4096;
  std::string text;
  std::array<char, kChunkBytes> chunk{};
  for (auto n = ::read(fd, chunk.data(), chunk.size()); n > 0;
       n = ::read(fd, chunk.data(), chunk.size())) {
    text.append(chunk.data(), static_cast<std::size_t>(n));
  }
  return text;
}

// Writes `input` to the child's stdin and closes it. Even an empty write raises SIGPIPE once a
// fast child has exited, so nothing is written then.
inline void write_input(int fd, const std::string& input) {
  if (!input.empty()) {
    EXPECT_EQ(::write(fd, input.data(), input.size()), std::ssize(input));
  }
  ::close(fd);
}

}  // namespace cli_detail

// Runs the democue executable `program` with XDG_RUNTIME_DIR=runtime_base and `input` on stdin.
// What it prints must be one schema-valid envelope (valid_envelope).
inline Printed run_democue(const std::string& program, const std::vector<std::string>& args,
                           const std::filesystem::path& runtime_base,
                           const std::string& input = "") {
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
  std::vector<std::string> argv{program};
  argv.insert(argv.end(), args.begin(), args.end());
  std::vector<std::string> env = cli_detail::environment_with(runtime_base);
  pid_t pid = 0;  // NOLINT(misc-include-cleaner): pid_t lives in a private Darwin header
  EXPECT_EQ(posix_spawn(&pid, program.c_str(), &actions, &attributes,
                        cli_detail::c_strings(argv).data(), cli_detail::c_strings(env).data()),
            0);
  posix_spawnattr_destroy(&attributes);
  posix_spawn_file_actions_destroy(&actions);
  ::close(out.at(1));
  ::close(in.at(0));
  cli_detail::write_input(in.at(1), input);
  const std::string printed = cli_detail::read_all(out.at(0));
  ::close(out.at(0));
  int status = 0;
  EXPECT_EQ(::waitpid(pid, &status, 0), pid);
  EXPECT_TRUE(valid_envelope(printed));
  return {
      .exit_code = WEXITSTATUS(status),
      .envelope = nlohmann::json::parse(printed, nullptr, false),
  };
}

}  // namespace democue::test
