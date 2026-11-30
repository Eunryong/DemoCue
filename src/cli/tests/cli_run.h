#pragma once

#include <gtest/gtest.h>
#include <stdlib.h>

#include <filesystem>
#include <string>
#include <variant>
#include <vector>

#include "democue/protocol/runtime.h"
#include "democue_test/cli.h"
#include "democue_test/temp_path.h"

namespace democue::test {

// The real democue (DEMOCUE) with a runtime directory of its own per test.
class CliTest : public testing::Test {
 protected:
  void SetUp() override {
    std::filesystem::create_directories(base_);
    // NOLINTNEXTLINE(concurrency-mt-unsafe,misc-include-cleaner): set before any thread starts
    ::setenv("XDG_RUNTIME_DIR", base_.c_str(), 1);
    runtime_ = std::get<proto::RuntimeDir>(proto::runtime_dir());
  }
  void TearDown() override { std::filesystem::remove_all(base_); }

  [[nodiscard]] Printed democue(const std::vector<std::string>& args,
                                const std::string& input = "") const {
    return run_democue(DEMOCUE, args, base_, input);
  }
  [[nodiscard]] const proto::RuntimeDir& runtime() const { return runtime_; }
  [[nodiscard]] const std::filesystem::path& base() const { return base_; }

 private:
  std::filesystem::path base_ = short_temp_path();
  proto::RuntimeDir runtime_;
};

inline std::string error_code(const Printed& r) { return r.envelope.at("error").at("code"); }

}  // namespace democue::test
