#!/bin/sh
# Compile and run the head unit's host-side checks (no hardware needed).
set -eu
cd "$(dirname "$0")/.."
out_dir="${KIROCREW_SCRATCH:-${TMPDIR:-/tmp}}"
out="$out_dir/headunit-units-test"
${CXX:-c++} -std=c++11 -Wall -Wextra -pedantic -Isrc src/units.cpp test/units_test.cpp -o "$out"
"$out"
