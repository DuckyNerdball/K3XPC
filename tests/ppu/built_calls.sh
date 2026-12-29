#!/bin/sh
# Functions reached through code addresses the game builds itself give back results like any function behind a pointer (see built_calls.py).
# usage: tests/ppu/built_calls.sh [EBOOT [hooks.txt]]   default: Killzone 3 1.14 and tools/ppurecomp/hooks.txt
set -e
cd "$(dirname "$0")/../.."
. ./env.sh >/dev/null 2>&1
EBOOT=${1:-../BCUS98234/USRDIR/EBOOT.elf}; HOOKS=${2:-tools/ppurecomp/hooks.txt}; W=build/tests/built_calls
mkdir -p $W
clang-cl -nologo -std:c++20 -O2 -EHsc -D_CRT_SECURE_NO_WARNINGS tools/ppurecomp/main.cpp tools/ppurecomp/emit.cpp tools/ppurecomp/regs.cpp -Fe$W/ppurecomp.exe -Fo$W/
KZ_PPU_RESULTS=$W/results.txt $W/ppurecomp.exe "$EBOOT" $W/out "$HOOKS" > $W/log.txt
rm -rf $W/out
python tests/ppu/built_calls.py "$EBOOT" $W/results.txt
