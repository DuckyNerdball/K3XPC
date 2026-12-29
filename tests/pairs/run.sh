#!/bin/sh
# The loops that are done two rounds at once (tools/spurecomp/pairs.py) against the ordinary translation. Usage: run.sh [runs per loop]
cd "$(dirname "$0")/../.." && . ./env.sh; export PYTHONDONTWRITEBYTECODE=1; E=../BCUS98234/USRDIR/EBOOT.elf; mkdir -p build/pairs_on build/pairs_off build/pairs
python tools/spurecomp/spurecomp.py $E build/pairs_on wws55 | head -1 & python tools/spurecomp/spurecomp.py $E build/pairs_off wws55 --no-pairs > /dev/null & wait
clang-cl -nologo -O2 -march=x86-64-v3 -std:c++20 -EHsc -GS- -w -clang:-frounding-math -clang:-fdenormal-fp-math=preserve-sign -clang:-ffp-contract=off -DKZ_PAIRS_COUNT -Iruntime/include tests/pairs/pairs_test.cpp -Fobuild/pairs/ -Febuild/pairs/pairs_test.exe && build/pairs/pairs_test.exe "${1:-20000}"
