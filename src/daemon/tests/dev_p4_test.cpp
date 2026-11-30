#include "dev_p4.h"

#include <gtest/gtest.h>

#include <optional>
#include <string>

namespace democue::dev {
namespace {

TEST(DevP4Test, RunTimedCapturesStdoutExitCodeAndTime) {
  const Timed echo = run_timed({"/bin/echo", "hello"});
  EXPECT_EQ(echo.out, "hello\n");
  EXPECT_EQ(echo.exit_code, 0);
  EXPECT_GT(echo.external_ms, 0);
  EXPECT_EQ(run_timed({"/usr/bin/false"}).exit_code, 1);
}

TEST(DevP4Test, ASampleTakesTheReportedTimeFromTheEnvelope) {
  const Timed ok{
      .external_ms = 12.5,
      .exit_code = 0,
      .out = R"({"ok":true,"data":{},"error":null,"meta":{"elapsed_ms":7}})"
             "\n",
  };
  const P4Sample sample = p4_sample(3, ok);
  EXPECT_EQ(sample.i, 3);
  EXPECT_DOUBLE_EQ(sample.external_ms, 12.5);
  EXPECT_EQ(sample.elapsed_ms, 7);
  EXPECT_TRUE(sample.ok);
}

TEST(DevP4Test, AnErrorOrAnythingElseIsAFailedSample) {
  const Timed error{
      .external_ms = 1,
      .exit_code = 1,
      .out = R"({"ok":false,"data":null,"error":{},"meta":{"elapsed_ms":2}})"
             "\n",
  };
  EXPECT_FALSE(p4_sample(0, error).ok);
  EXPECT_EQ(p4_sample(0, error).elapsed_ms, 2);
  const Timed garbage{.external_ms = 1, .exit_code = 0, .out = "not json"};
  EXPECT_FALSE(p4_sample(0, garbage).ok);
  EXPECT_EQ(p4_sample(0, garbage).elapsed_ms, std::nullopt);
}

}  // namespace
}  // namespace democue::dev
