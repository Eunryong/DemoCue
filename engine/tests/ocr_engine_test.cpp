#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "democue/ocr.h"
#include "democue_test/temp_path.h"

TEST(OcrEngine, RejectsMissingModelFile) {
  const democue::OcrModelPaths paths{
      .detector = "no/such/det.onnx",
      .recognizer = "no/such/rec.onnx",
      .dictionary = "no/such/dict.txt",
  };
  EXPECT_THROW(democue::OnnxRuntimeOcrEngine{paths}, std::runtime_error);
}

TEST(OcrEngine, RejectsModelFileThatIsNotOnnx) {
  const std::filesystem::path model = democue::test::unique_temp_path("not_onnx") += ".onnx";
  std::ofstream(model) << "not a model";
  const democue::OcrModelPaths paths{
      .detector = model,
      .recognizer = model,
      .dictionary = "no/such/dict.txt",
  };
  EXPECT_THROW(democue::OnnxRuntimeOcrEngine{paths}, std::runtime_error);
}
