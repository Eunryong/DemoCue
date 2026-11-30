#!/usr/bin/env bash
# Requires `cmake --preset debug` first.
set -euo pipefail

root="$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
llvm=/opt/homebrew/opt/llvm/bin
cd "$root"

git ls-files -z '*.cpp' '*.h' | xargs -0 "$llvm/clang-format" --dry-run --Werror

"$llvm/run-clang-tidy" -quiet -p build/debug -clang-tidy-binary "$llvm/clang-tidy" \
  "^$root/(engine|compare|cli|daemon|protocol)/"
