#include <gtest/gtest.h>

#include <stdexcept>

#include "democue/morphs.h"

TEST(KiwiTaggerLoad, RejectsAMissingModelDirectory) {
  EXPECT_THROW(democue::KiwiTagger("no/such/kiwi"), std::runtime_error);
}
