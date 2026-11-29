#include "dev_eval.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "democue_test/temp_path.h"

namespace democue::dev {
namespace {

namespace fs = std::filesystem;

class DevEvalTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = test::unique_temp_path("dev_eval");
    fs::remove_all(dir_);
    fs::create_directories(dir_);
  }
  void TearDown() override { fs::remove_all(dir_); }

  // One E1 run with a single shifted problem line at [1 s, 3 s].
  void add_run(const std::string& variant, const std::string& split, const std::string& items) {
    write(variant + ".labels.json",
          R"({"variant":")" + variant + R"(","set":"E1","app":"x","split":")" + split +
              R"(","input":{},"units":[{"line":0,"text":"","heard_text":"","t_start_ms":1000,)"
              R"("t_end_ms":3000,"expected_type":"content_sync",)"
              R"("expected_cause":["screen_timing"],"detectable":true}],"scenes":[]})");
    write(variant + ".report.json",
          R"({"session_id":"s","partial":false,"processing":{"wall_time_ms":1,)"
          R"("realtime_factor":1,"dropped_total":0},"summary":{"duration_ms":60000},"items":[)" +
              items + "]}");
    runs_ += (dir_ / (variant + ".labels.json")).string() + '\t' +
             (dir_ / (variant + ".report.json")).string() + '\n';
  }

  void write(const std::string& name, const std::string& text) const {
    std::ofstream(dir_ / name) << text;
  }

  [[nodiscard]] std::string eval(const std::string& runs) const {
    write("runs.tsv", runs);
    const std::ostringstream out;
    std::streambuf* const old = std::cout.rdbuf(out.rdbuf());
    try {
      run_dev_eval(dir_ / "runs.tsv");
    } catch (...) {
      std::cout.rdbuf(old);
      throw;
    }
    std::cout.rdbuf(old);
    return out.str();
  }

  std::string runs_ = "# labels\treport\n\n";  // NOLINT(*-non-private-member-*): test fixture

 private:
  fs::path dir_;
};

TEST_F(DevEvalTest, GroupsRecallBySetShiftSplitAndAll) {
  add_run("e1_car_p3", "tune",
          R"({"t":{"t_ms":2000,"wall":null},"type":"content_sync","cause":"screen_timing",)"
          R"("evidence":{"line":0,"speech":null}})");
  add_run("e1_work_p5", "eval", "");
  const std::string out = eval(runs_);
  EXPECT_NE(out.find("\ne1_car_p3\tE1\ttune\t60000\t0\t1\t0\t0\t1\t0\n"), std::string::npos) << out;
  EXPECT_NE(out.find("\nE1\t2\t2\t1\t0.500\t"), std::string::npos) << out;
  EXPECT_NE(out.find("\nE1 +3s\t1\t1\t1\t1.000\t"), std::string::npos) << out;
  EXPECT_NE(out.find("\nE1 +5s\t1\t1\t0\t0.000\t"), std::string::npos) << out;
  EXPECT_NE(out.find("\ntune\t1\t1\t1\t1.000\t"), std::string::npos) << out;
  EXPECT_NE(out.find("\neval\t1\t1\t0\t0.000\t"), std::string::npos) << out;
  EXPECT_NE(out.find("\nall\t2\t2\t1\t0.500\t"), std::string::npos) << out;
}

TEST_F(DevEvalTest, LineWithoutTabThrows) { EXPECT_ANY_THROW(static_cast<void>(eval("a.json\n"))); }

}  // namespace
}  // namespace democue::dev
