#include <iostream>

namespace {

// Shell convention for usage errors (design.md 8.1 exit codes).
constexpr int kExitArgumentError = 2;

}  // namespace

int main() {
  std::cerr << "usage: democue <command> [options]\n";
  return kExitArgumentError;
}
