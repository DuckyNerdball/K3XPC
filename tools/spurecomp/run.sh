#!/bin/sh
# Recompiles all SPU programs of the EBOOT into generated/spu. run.sh [program ...] [options: docs/SPU.md]
cd "$(dirname "$0")/../.." && build/tools/ppurecomp.exe --spu "${EBOOT:-../BCUS98234/USRDIR/EBOOT.elf}" generated/spu "$@"
