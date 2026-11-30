#pragma once

#include <iostream>
#include <sstream>
#include <streambuf>
#include <string>

namespace democue::test {

// Sends std::cout to a string until destroyed, so a throwing call under test cannot leave
// std::cout pointing at a dead buffer for the tests after it.
class CaptureCout {
 public:
  CaptureCout() : old_(std::cout.rdbuf(out_.rdbuf())) {}
  ~CaptureCout() { std::cout.rdbuf(old_); }
  CaptureCout(const CaptureCout&) = delete;
  CaptureCout& operator=(const CaptureCout&) = delete;
  CaptureCout(CaptureCout&&) = delete;
  CaptureCout& operator=(CaptureCout&&) = delete;

  [[nodiscard]] std::string str() const { return out_.str(); }

 private:
  std::ostringstream out_;
  std::streambuf* old_;
};

}  // namespace democue::test
