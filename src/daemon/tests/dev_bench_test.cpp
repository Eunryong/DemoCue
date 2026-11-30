#include "dev_bench.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <streambuf>
#include <string>

#include "democue_test/capture_cout.h"
#include "democue_test/temp_path.h"

namespace democue::dev {
namespace {

namespace fs = std::filesystem;

constexpr int kOcrAfterStartMs = 1000;        // 300 ms after stable at speed 1
constexpr int kOcrAfterStartAtTwiceMs = 650;  // 300 ms after stable at speed 2

class DevBenchTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = test::unique_temp_path("dev_bench");
    fs::remove_all(dir_);
    fs::create_directories(dir_);
    write_summary(R"("speed":1,)");
    const std::string second = R"(,"fps":{"vision":30},"queue":{"frame":0}})";
    write("metrics.jsonl", R"({"t_ms":1000)" + second + "\n" + R"({"t_ms":2000)" + second + "\n");
    write("utterances.jsonl", "");
  }
  void TearDown() override { fs::remove_all(dir_); }

  void write(const char* name, const std::string& text) const {
    std::ofstream(dir_ / name) << text;
  }

  // summary.json with the given speed field: a number, null (speed=max) or absent (older logs).
  void write_summary(const std::string& speed) const {
    write("summary.json",
          R"({"duration_ms":3000,)" + speed +
              R"("counts":{"frames_in":90,"frames_processed":90,)"
              R"("frames_dropped":0,"log_dropped":0,"ocr_dropped_queue_full":0,)"
              R"("ocr_dropped_superseded":0},"latency_ms":{"vision":{"p50":5,"p95":9,"max":9,)"
              R"("count":90},"decode_late":{"p50":1,"p95":2,"max":2,"count":90}}})"
              "\n");
  }

  // One scene that starts at 1,000 ms, is stable at 1,700 ms (media time) and is OCR'd
  // `latency_ms` of session time after its start.
  void write_one_ocr(int latency_ms) const {
    write("scenes.jsonl",
          R"({"event":"scene_start","scene_id":0,"t_ms":1000,"transition":"gradual"})"
          "\n"
          R"({"event":"scene_stable","scene_id":0,"t_ms":1700})"
          "\n"
          R"({"event":"scene_ocr","scene_id":0,"ocr_status":"ready","ocr_latency_ms":)" +
              std::to_string(latency_ms) +
              R"(,"detect_ms":100,"recognize_ms":150})"
              "\n");
  }

  [[nodiscard]] std::string bench() const {
    const test::CaptureCout out;
    run_dev_bench(
        {.log_dir = dir_, .labels = std::nullopt, .script = std::nullopt, .audio = std::nullopt});
    return out.str();
  }

 private:
  fs::path dir_;
};

// P2 counts from the moment the scene became stable (design.md 9.4), so the fade and the stable
// wait are left out: 1,000 ms after the start is 300 ms after stable.
TEST_F(DevBenchTest, ReportsOcrLatencyFromTheStableTime) {
  write_one_ocr(kOcrAfterStartMs);
  const std::string out = bench();
  EXPECT_NE(out.find("speed\t1\n"), std::string::npos) << out;
  EXPECT_NE(out.find("ocr_latency_ms\tp50 1000\tp95 1000\tmax 1000\n"), std::string::npos) << out;
  EXPECT_NE(out.find("ocr_latency_from_stable_ms\tp50 300\tp95 300\tmax 300\n"), std::string::npos)
      << out;
}

// At speed 2 the 700 ms of media time from start to stable pass in 350 ms of session time, so an
// OCR 650 ms after the start is 300 ms after stable, not -50 ms.
TEST_F(DevBenchTest, ConvertsTheStableWaitBySpeed) {
  write_summary(R"("speed":2,)");
  write_one_ocr(kOcrAfterStartAtTwiceMs);
  const std::string out = bench();
  EXPECT_NE(out.find("speed\t2\n"), std::string::npos) << out;
  EXPECT_NE(out.find("ocr_latency_from_stable_ms\tp50 300\tp95 300\tmax 300\n"), std::string::npos)
      << out;
  EXPECT_NE(out.find("part.start_to_stable_ms\tp50 350\tp95 350\tmax 350\n"), std::string::npos)
      << out;
}

TEST_F(DevBenchTest, ReadsALogWithoutSpeedAsSpeedOne) {
  write_summary("");
  write_one_ocr(kOcrAfterStartMs);
  testing::internal::CaptureStderr();
  const std::string out = bench();
  const std::string err = testing::internal::GetCapturedStderr();
  EXPECT_NE(out.find("ocr_latency_from_stable_ms\tp50 300\tp95 300\tmax 300\n"), std::string::npos)
      << out;
  EXPECT_NE(err.find("summary.json has no speed"), std::string::npos) << err;
}

TEST_F(DevBenchTest, ReportsSpeedMax) {
  write_summary(R"("speed":null,)");
  write("scenes.jsonl", "");
  const std::string out = bench();
  EXPECT_NE(out.find("speed\tmax\n"), std::string::npos) << out;
}

// A failing bench must hand std::cout back, or every later test in this process writes into a
// destroyed buffer.
TEST_F(DevBenchTest, RestoresCoutWhenTheBenchThrows) {
  std::streambuf* const before = std::cout.rdbuf();
  EXPECT_THROW((void)bench(), std::runtime_error);  // no scenes.jsonl
  EXPECT_EQ(std::cout.rdbuf(), before);
}

}  // namespace
}  // namespace democue::dev
