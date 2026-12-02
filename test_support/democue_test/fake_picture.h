#pragma once

#include <opencv2/core.hpp>

#include "democue/picture.h"

namespace democue::test {

// Returns the same scores for every keyframe; the model boundary of the video path.
class FakePictureEncoder final : public PictureEncoder {
 public:
  explicit FakePictureEncoder(PictureScores scores = {}) : scores_(scores) {}

  PictureScores score(const cv::Mat& /*bgr*/) override { return scores_; }

 private:
  PictureScores scores_;
};

}  // namespace democue::test
