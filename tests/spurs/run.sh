#!/bin/sh
# Builds and runs the SPU runtime and SPURS tests. usage: tests/spurs/run.sh [test name]
# environment: B = build directory (default build/spurs), JOBS, EBOOT (default: Killzone 3 1.14, whose code this tree links; the Killzone 2 tests are skipped then)
set -e
cd "$(dirname "$0")/../.."
. ./env.sh
B=${B:-build/spurs}
[ -f "$B/build.ninja" ] || cmake -S . -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl > /dev/null
ninja -C "$B" -j "${JOBS:-7}" spurs_tests | grep -E "error|FAILED" || true
python tests/spurs/make_data.py "$B/inflate.bin"
timeout 300 "$B/spurs_tests.exe" "${EBOOT:-../BCUS98234/USRDIR/EBOOT.elf}" "$B/inflate.bin" "$@"
