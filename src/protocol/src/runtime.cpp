#include "democue/protocol/runtime.h"

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

#include "democue/protocol/errors.h"
#include "democue/protocol/framing.h"
#include "democue/protocol/time.h"

namespace democue::proto {

namespace {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;

constexpr auto kOwnerOnlyDir = static_cast<unsigned>(fs::perms::owner_all);
constexpr auto kOwnerOnlyFile =
    static_cast<unsigned>(fs::perms::owner_read | fs::perms::owner_write);
constexpr int kAppend = O_WRONLY | O_APPEND | O_CREAT;
constexpr std::string_view kStartEvent = "start";

Error runtime_error(const std::string& message, const fs::path& path) {
  return {
      .code = ErrorCode::kEngineError,
      .message = message,
      .details = {{"path", path}},
  };
}

std::optional<fs::path> runtime_base() {
  const char* xdg = std::getenv("XDG_RUNTIME_DIR");  // NOLINT(concurrency-mt-unsafe): no setenv
  if (xdg != nullptr && *xdg != '\0') {
    return fs::path(xdg);
  }
  std::error_code ec;
  fs::path tmp = fs::temp_directory_path(ec);
  return ec ? std::nullopt : std::optional(std::move(tmp));
}

// A directory another user owns or can enter would let them drive the session (design.md 9.6).
std::optional<Error> verify_owner_only(const fs::path& dir) {
  std::error_code ec;
  const fs::file_status status = fs::symlink_status(dir, ec);
  struct stat info{};
  if (ec || status.type() != fs::file_type::directory || ::lstat(dir.c_str(), &info) != 0) {
    return runtime_error("runtime path is not a directory", dir);
  }
  const fs::perms others = status.permissions() & (fs::perms::group_all | fs::perms::others_all);
  if (info.st_uid != ::geteuid() || others != fs::perms::none) {
    return runtime_error("runtime directory is not owner-only (0700)", dir);
  }
  return std::nullopt;
}

std::variant<SessionRecord, Error> parse_record(const std::string& line, const fs::path& registry) {
  const json record = json::parse(line, nullptr, false);
  Error malformed = runtime_error("malformed registry line: " + line, registry);
  try {
    const auto started = parse_time(record.at("t").get<std::string>());
    const auto* wall = started ? std::get_if<WallTime>(&*started) : nullptr;
    if (wall == nullptr) {
      return malformed;
    }
    return SessionRecord{
        .session_id = record.at("session_id").get<std::string>(),
        .log_dir = record.at("log_dir").get<std::string>(),
        .pid = record.at("pid").get<std::int64_t>(),
        .started = *wall,
    };
  } catch (const json::exception&) {  // a missing field or a wrong type
    return malformed;
  }
}

}  // namespace

std::variant<RuntimeDir, Error> runtime_dir() {
  const auto base = runtime_base();
  if (!base) {
    return runtime_error("no temp directory; set XDG_RUNTIME_DIR or TMPDIR", "");
  }
  const fs::path dir = *base / "democue";
  RuntimeDir runtime{
      .dir = dir,
      .socket = dir / "democued.sock",
      .lock = dir / "democued.lock",
      .registry = dir / "sessions.jsonl",
      .daemon_log = dir / "democued.log",
  };
  // sun_path holds the path and its terminating NUL (macOS: 104 bytes).
  if (runtime.socket.native().size() >= sizeof(sockaddr_un::sun_path)) {
    return runtime_error("socket path is too long for a Unix socket", runtime.socket);
  }
  if (::mkdir(dir.c_str(), kOwnerOnlyDir) != 0 && errno != EEXIST) {
    return runtime_error("cannot create the runtime directory", dir);
  }
  if (auto error = verify_owner_only(dir)) {
    return *std::move(error);
  }
  return runtime;
}

std::filesystem::path sibling_executable(std::string_view name) {
  std::error_code ec;
#ifdef __APPLE__
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  _NSGetExecutablePath(path.data(), &size);
  const fs::path self = fs::weakly_canonical(path.c_str(), ec);
#else
  const fs::path self = fs::read_symlink("/proc/self/exe", ec);
#endif
  return self.parent_path() / name;
}

std::optional<std::int64_t> lock_pid(const RuntimeDir& runtime) {
  std::int64_t pid = 0;
  if (std::ifstream in(runtime.lock); in >> pid && pid > 0) {
    return pid;
  }
  return std::nullopt;
}

std::optional<Error> append_session(const fs::path& file, const SessionRecord& record) {
  const json fields{
      {"event", kStartEvent}, {"session_id", record.session_id},  {"log_dir", record.log_dir},
      {"pid", record.pid},    {"t", format_wall(record.started)},
  };
  const std::string line = fields.dump() + '\n';
  const UniqueFd fd(::open(file.c_str(), kAppend, kOwnerOnlyFile));  // NOLINT: open(2) vararg
  if (fd.get() < 0 || ::write(fd.get(), line.data(), line.size()) != std::ssize(line)) {
    return runtime_error("cannot append to the session list", file);
  }
  return std::nullopt;
}

std::variant<std::optional<SessionRecord>, Error> find_session(
    const fs::path& file, const std::optional<std::string>& session_id) {
  std::optional<SessionRecord> found;
  std::ifstream in(file);
  for (std::string line; std::getline(in, line);) {
    auto record = parse_record(line, file);
    if (auto* error = std::get_if<Error>(&record)) {
      return std::move(*error);
    }
    auto& parsed = std::get<SessionRecord>(record);
    if (!session_id || parsed.session_id == *session_id) {
      found = std::move(parsed);
    }
  }
  return found;
}

}  // namespace democue::proto
