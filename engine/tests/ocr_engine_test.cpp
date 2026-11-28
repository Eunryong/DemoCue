#include <gtest/gtest.h>

#include <stdexcept>

#include "democue/ocr.h"

TEST(OcrEngine, RejectsMissingModelFile) {
  const democue::OcrModelPaths paths{
      .detector = "no/such/det.onnx",
      .recognizer = "no/such/rec.onnx",
      .dictionary = "no/such/dict.txt",
  };
  EXPECT_THROW(democue::OcrEngine{paths}, std::runtime_error);
}
