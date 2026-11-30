#include "democue/version.h"

#include <gtest/gtest.h>

#include <string_view>

TEST(EngineVersion, ReportsConfiguredProjectVersion) {
  EXPECT_EQ(democue::engine_version(), std::string_view{DEMOCUE_EXPECTED_VERSION});
}
