#include "dev_bench.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

#include "democue_test/temp_path.h"

namespace democue::dev {
namespace {

namespace fs = std::filesystem;

class DevBenchTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = test::unique_temp_path("dev_bench");
    fs::remove_all(dir_);
    fs::create_directories(dir_);
    write("summary.json",
          R"({"duration_ms":3000,"counts":{"frames_in":90,"frames_processed":90,)"
          R"("frames_dropped":0,"log_dropped":0,"ocr_dropped_queue_full":0,)"
          R"("ocr_dropped_superseded":0},"latency_ms":{"vision":{"p50":5,"p95":9,"max":9,)"
          R"("count":90},"decode_late":{"p50":1,"p95":2,"max":2,"count":90}}})"
          "\n");
    const std::string second = R"(,"fps":{"vision":30},"queue":{"frame":0}})";
    write("metrics.jsonl", R"({"t_ms":1000)" + second + "\n" + R"({"t_ms":2000)" + second + "\n");
    write("utterances.jsonl", "");
  }
  void TearDown() override { fs::remove_all(dir_); }

  void write(const char* name, const std::string& text) const {
    std::ofstream(dir_ / name) << text;
  }

  [[nodiscard]] std::string bench() const {
    const std::ostringstream out;
    std::streambuf* const old = std::cout.rdbuf(out.rdbuf());
    run_dev_bench(
        {.log_dir = dir_, .labels = std::nullopt, .script = std::nullopt, .audio = std::nullopt});
    std::cout.rdbuf(old);
    return out.str();
  }

 private:
  fs::path dir_;
};

// P2 counts from the moment the scene became stable (design.md 9.4), so the fade and the stable
// wait are left out: 1,000 ms after the start is 300 ms after stable.
TEST_F(DevBenchTest, ReportsOcrLatencyFromTheStableTime) {
  write("scenes.jsonl",
        R"({"event":"scene_start","scene_id":0,"t_ms":1000,"transition":"gradual"})"
        "\n"
        R"({"event":"scene_stable","scene_id":0,"t_ms":1700})"
        "\n"
        R"({"event":"scene_ocr","scene_id":0,"ocr_status":"ready","ocr_latency_ms":1000,)"
        R"("detect_ms":100,"recognize_ms":150})"
        "\n");
  const std::string out = bench();
  EXPECT_NE(out.find("ocr_latency_ms\tp50 1000\tp95 1000\tmax 1000\n"), std::string::npos) << out;
  EXPECT_NE(out.find("ocr_latency_from_stable_ms\tp50 300\tp95 300\tmax 300\n"), std::string::npos)
      << out;
}

}  // namespace
}  // namespace democue::dev
