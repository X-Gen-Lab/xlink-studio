#!/usr/bin/env bash
# Run all SDK cases in MSYS2 UCRT64 after bootstrap, using the pinned checkout.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
work=${1:-build-sdk}
cmake -S "$work/src" -B "$work/build" -DXLINK_BUILD_TESTS=ON -DXLINK_BUILD_EXAMPLES=ON \
  -DXLINK_TEST_GTEST=ON "-DCMAKE_PROJECT_XLink_INCLUDE=$(cygpath -am tests/windows/sdk-fixtures.cmake)"
cmake --build "$work/build" --parallel 3

# The five MCU ledgers hash sorted pathlib paths. Their archived digest uses
# POSIX, case-sensitive ordering. Run those same scripts with MSYS Python.
ctest --test-dir "$work/build" -C Release --output-on-failure --no-tests=error \
  -E '^integration[.](kernel|transport|messaging|network|assurance)-resources$'
for component in kernel transport messaging network assurance; do
  /usr/bin/python3 "$work/src/tests/integration/$component/measure.py"
done
