#include "dev_tag.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <nlohmann/json.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "democue/speech.h"
#include "democue_test/temp_path.h"

namespace democue::dev {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr std::string_view kPartial =
    R"({"event":"utterance","utterance_id":0,"status":"partial","t_start_ms":600,)"
    R"("t_end_ms":1100,"text":"매","words":[{"text":"매","t_start_ms":640,"t_end_ms":900,)"
    R"("prob":0.500}],"avg_prob":0.500,"degraded":false,"asr_latency_ms":null,"decode_ms":null})";
constexpr std::string_view kFinal =
    R"({"event":"utterance","utterance_id":0,"status":"final","t_start_ms":600,"t_end_ms":2400,)"
    R"("text":"매출을 봐요","words":[{"text":"매출을","t_start_ms":640,"t_end_ms":1000,)"
    R"("prob":0.5,"morphs":[["옛것","NNG",0,2]]},{"text":"봐요","t_start_ms":1100,"t_end_ms":1500,)"
    R"("prob":0.25}],"avg_prob":0.375,"degraded":true,"asr_latency_ms":null,"decode_ms":251})";

// Stands in for Kiwi: the first syllable of every word that has more than one.
void first_syllables(std::span<Word> words) {
  constexpr std::size_t kSyllableBytes = 3;
  for (Word& w : words) {
    w.morphs.clear();
    if (w.text.size() > kSyllableBytes) {
      w.morphs.push_back(
          {.form = w.text.substr(0, kSyllableBytes), .tag = "NNG", .begin = 0, .end = 1});
    }
  }
}

std::vector<std::string> lines_of(const fs::path& file) {
  std::ifstream in(file);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) {
    lines.push_back(line);
  }
  return lines;
}

// A log directory holding kPartial and kFinal, removed after the test.
class LogDir {
 public:
  LogDir() {
    fs::create_directories(path_);
    std::ofstream(file()) << kPartial << '\n' << kFinal << '\n';
  }
  LogDir(const LogDir&) = delete;
  LogDir& operator=(const LogDir&) = delete;
  LogDir(LogDir&&) = delete;
  LogDir& operator=(LogDir&&) = delete;
  ~LogDir() { fs::remove_all(path_); }

  [[nodiscard]] const fs::path& path() const { return path_; }
  [[nodiscard]] fs::path file() const { return path_ / "utterances.jsonl"; }

 private:
  fs::path path_ = test::unique_temp_path("tag");
};

TEST(DevTagTest, FinalsGetTheNewMorphemesAndEverythingElseStays) {
  const LogDir log;
  EXPECT_EQ(retag_morphs(log.path(), first_syllables).size(), 1U);

  const std::vector<std::string> lines = lines_of(log.file());
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(lines.at(0), kPartial);
  json expected = json::parse(kFinal);
  expected.at("words").at(0).update(json{{"morphs", json::parse(R"([["매","NNG",0,1]])")}});
  expected.at("words").at(1).update(json{{"morphs", json::parse(R"([["봐","NNG",0,1]])")}});
  EXPECT_EQ(json::parse(lines.at(1)), expected);
}

TEST(DevTagTest, TaggingTwiceWritesTheSameLog) {
  const LogDir log;
  retag_morphs(log.path(), first_syllables);
  const std::vector<std::string> once = lines_of(log.file());
  retag_morphs(log.path(), first_syllables);
  EXPECT_EQ(lines_of(log.file()), once);
}

TEST(DevTagTest, AMalformedLineIsNamedAndTheLogIsLeftAsItWas) {
  const LogDir log;
  std::ofstream(log.file(), std::ios::app) << "{\n";
  try {
    retag_morphs(log.path(), first_syllables);
    FAIL() << "a malformed line was accepted";
  } catch (const std::runtime_error& e) {
    EXPECT_NE(std::string(e.what()).find("utterances.jsonl:3"), std::string::npos) << e.what();
  }
  EXPECT_EQ(lines_of(log.file()),
            (std::vector<std::string>{std::string(kPartial), std::string(kFinal), "{"}));
}

}  // namespace
}  // namespace democue::dev
