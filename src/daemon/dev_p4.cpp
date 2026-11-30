#include "dev_p4.h"

#include <spawn.h>
#include <sys/fcntl.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#else
#include <sys/utsname.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <ratio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "democue/protocol/runtime.h"
#include "democue/shared/spawn.h"
#include "democue/shared/units.h"
#include "ocr_eval.h"

namespace democue::dev {

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr double kMax = 100;
constexpr std::chrono::seconds kObservePeriod{1};  // P4: observe at 1 Hz (design.md 9.4)
constexpr int kSecondsPerMinute = 60;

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

#ifdef __APPLE__
std::string sysctl_text(const char* name) {
  std::size_t size = 0;
  sysctlbyname(name, nullptr, &size, nullptr, 0);
  std::string value(size, '\0');
  sysctlbyname(name, value.data(), &size, nullptr, 0);
  value.resize(value.find('\0'));  // drops the terminating NUL
  return value;
}

std::int64_t sysctl_number(const char* name) {
  std::int64_t value = 0;  // hw.ncpu fills 4 bytes, hw.memsize 8; both little-endian
  std::size_t size = sizeof value;
  sysctlbyname(name, &value, &size, nullptr, 0);
  return value;
}

void print_host() {
  std::cout << "cpu\t" << sysctl_text("machdep.cpu.brand_string") << "\nncpu\t"
            << sysctl_number("hw.ncpu") << "\nmemsize\t" << sysctl_number("hw.memsize")
            << "\nos\tmacOS " << sysctl_text("kern.osproductversion") << '\n';
}
#else
void print_host() {
  std::string cpu = "unknown";
  std::ifstream info("/proc/cpuinfo");
  for (std::string line; std::getline(info, line);) {
    if (line.starts_with("model name")) {
      cpu = line.substr(line.find(':') + 2);
      break;
    }
  }
  utsname os{};
  ::uname(&os);
  std::cout << "cpu\t" << cpu << "\nncpu\t" << ::sysconf(_SC_NPROCESSORS_ONLN) << "\nmemsize\t"
            << ::sysconf(_SC_PHYS_PAGES) * ::sysconf(_SC_PAGE_SIZE) << "\nos\t" << os.sysname << ' '
            << os.release << '\n';
}
#endif

void print_stats(const char* name, const std::vector<double>& values) {
  if (values.empty()) {
    std::cout << name << "\tno samples\n";
    return;
  }
  std::cout << name << "\tp50 " << percentile(values, kP50) << "\tp95 " << percentile(values, kP95)
            << "\tmax " << percentile(values, kMax) << "\tcount " << values.size() << '\n';
}

void print_summary(const std::vector<P4Sample>& samples) {
  std::vector<double> external;
  std::vector<double> elapsed;
  int failures = 0;
  for (const P4Sample& s : samples) {
    external.push_back(s.external_ms);
    if (s.elapsed_ms) {
      elapsed.push_back(static_cast<double>(*s.elapsed_ms));
    }
    failures += s.ok ? 0 : 1;
  }
  print_stats("external_ms", external);
  print_stats("elapsed_ms", elapsed);
  std::cout << "failures\t" << failures << '\n';
  print_host();
}

}  // namespace

Timed run_timed(const std::vector<std::string>& argv) {
  std::array<int, 2> out{};
  if (::pipe(out.data()) != 0) {
    throw std::runtime_error("cannot create a pipe");
  }
  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, out.at(1), STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, STDERR_FILENO, STDERR_FILENO);
  posix_spawnattr_t attributes{};
  posix_spawnattr_init(&attributes);
  keep_fds_below(attributes, actions, 0, STDERR_FILENO + 1);
  std::vector<std::string> args = argv;
  std::vector<char*> pointers;
  pointers.reserve(args.size() + 1);
  for (std::string& arg : args) {
    pointers.push_back(arg.data());
  }
  pointers.push_back(nullptr);
  pid_t pid = 0;  // NOLINT(misc-include-cleaner): pid_t lives in a private Darwin header
  const auto started = std::chrono::steady_clock::now();
  const int failed =
      posix_spawn(&pid, args.front().c_str(), &actions, &attributes, pointers.data(), environ);
  posix_spawnattr_destroy(&attributes);
  posix_spawn_file_actions_destroy(&actions);
  ::close(out.at(1));
  Timed timed;
  if (failed == 0) {
    timed.out = read_all(out.at(0));
  }
  ::close(out.at(0));
  int status = 0;
  if (failed != 0 || ::waitpid(pid, &status, 0) != pid) {
    throw std::runtime_error("cannot run " + args.front());
  }
  const std::chrono::duration<double, std::milli> elapsed =
      std::chrono::steady_clock::now() - started;
  timed.external_ms = elapsed.count();
  timed.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  return timed;
}

P4Sample p4_sample(int i, const Timed& run) {
  const json envelope = json::parse(run.out, nullptr, false);
  const bool is_envelope = envelope.is_object() && envelope.contains("ok") &&
                           envelope.contains("meta") && envelope.at("meta").contains("elapsed_ms");
  return {
      .i = i,
      .external_ms = run.external_ms,
      .elapsed_ms = is_envelope
                        ? std::optional(envelope.at("meta").at("elapsed_ms").get<std::int64_t>())
                        : std::nullopt,
      .ok = run.exit_code == 0 && is_envelope && envelope.at("ok") == true,
  };
}

void run_dev_p4(const DevP4Args& args) {
  fs::create_directories(args.out);
  const std::string democue = args.democue.value_or(proto::sibling_executable("democue")).string();
  std::vector<std::string> start{
      democue,        "start",
      "--video-kind", "file",
      "--video",      fs::absolute(args.video).string(),
      "--audio-kind", args.audio_kind,
      "--out",        fs::absolute(args.out / "sessions").string(),
  };
  if (args.audio) {
    start.insert(start.end(), {"--audio", fs::absolute(*args.audio).string()});
  }
  const Timed started = run_timed(start);
  if (started.exit_code != 0) {
    throw std::runtime_error("democue start failed: " + started.out);
  }
  std::cout << "start\t" << started.external_ms << " ms\n";
  std::ofstream log(args.out / "p4.jsonl");
  std::vector<P4Sample> samples;
  const auto first = std::chrono::steady_clock::now();
  for (int i = 0; i < args.minutes * kSecondsPerMinute; ++i) {
    std::this_thread::sleep_until(first + i * kObservePeriod);
    const P4Sample s = p4_sample(i, run_timed({democue, "observe"}));
    const json line{
        {"i", s.i},
        {"external_ms", s.external_ms},
        {"elapsed_ms", s.elapsed_ms ? json(*s.elapsed_ms) : json()},
        {"ok", s.ok},
    };
    log << line.dump() << '\n' << std::flush;
    samples.push_back(s);
  }
  const Timed stopped = run_timed({democue, "stop"});
  std::cout << "stop\texit " << stopped.exit_code << '\n';
  print_summary(samples);
}

}  // namespace democue::dev
