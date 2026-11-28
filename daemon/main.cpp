#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "dev_ocr.h"

namespace {

// Shell convention: 1 for runtime errors, 2 for usage errors (design.md 8.1 exit codes).
constexpr int kExitRuntimeError = 1;
constexpr int kExitArgumentError = 2;

constexpr std::array<std::string_view, 5> kRequiredFlags{
    "--images", "--labels", "--det", "--rec", "--dict",
};
constexpr std::array<std::string_view, 6> kFlags{
    "--images", "--labels", "--det", "--rec", "--dict", "--dump",
};

constexpr std::string_view kUsage =
    "usage: democued dev ocr --images <dir> --labels <dir> --det <onnx> --rec <onnx> --dict <txt> "
    "[--dump <dir>]\n";

std::optional<democue::dev::DevOcrArgs> parse_dev_ocr(std::span<const std::string_view> args) {
  std::map<std::string_view, std::string_view> flags;
  for (; args.size() >= 2; args = args.subspan(2)) {
    if (!args.front().starts_with("--") ||
        !flags.emplace(args.front(), args.subspan(1).front()).second) {
      return std::nullopt;
    }
  }
  const auto known = [](const auto& entry) {
    return std::ranges::find(kFlags, entry.first) != kFlags.end();
  };
  const auto required = [&](std::string_view flag) { return flags.contains(flag); };
  if (!args.empty() || !std::ranges::all_of(flags, known) ||
      !std::ranges::all_of(kRequiredFlags, required)) {
    return std::nullopt;
  }
  democue::dev::DevOcrArgs parsed{
      .images = flags.at("--images"),
      .labels = flags.at("--labels"),
      .detector = flags.at("--det"),
      .recognizer = flags.at("--rec"),
      .dictionary = flags.at("--dict"),
      .dump = std::nullopt,
  };
  if (flags.contains("--dump")) {
    parsed.dump = flags.at("--dump");
  }
  return parsed;
}

}  // namespace

// Dev commands are for people, not agents: plain-text output, no JSON envelope (CONTRIBUTING.md 4
// covers agent commands).
int main(int argc, char** argv) {
  // One boundary for files, models and OpenCV: any failure ends the run with exit 1.
  try {
    const auto raw = std::span(argv, static_cast<std::size_t>(argc));
    const std::vector<std::string_view> args(raw.begin(), raw.end());
    const auto command = std::span(args).subspan(std::min<std::size_t>(args.size(), 1));
    constexpr std::array<std::string_view, 2> kDevOcr{"dev", "ocr"};
    if (command.size() < 2 || !std::ranges::equal(command.first(2), kDevOcr)) {
      std::cerr << kUsage;
      return kExitArgumentError;
    }
    const auto parsed = parse_dev_ocr(command.subspan(2));
    if (!parsed) {
      std::cerr << kUsage;
      return kExitArgumentError;
    }
    democue::dev::run_dev_ocr(*parsed);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "democued: " << e.what() << '\n';
    return kExitRuntimeError;
  }
}
