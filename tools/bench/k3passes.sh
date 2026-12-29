# k3passes.sh NAME [ENV=VALUE...]: the card's time per pass for the two frames of build/runs/caps/k3_evacuation.kzc, replayed over and over at 2160 lines (H=720 for another height) with
# build/svc/rsxreplay.exe --fast; written to build/runs/k3passes_NAME.txt. Compare two with tools/bench/k3passcmp.py A B. Run twice: the card's clock follows its load.
cd "$(dirname "$0")/../.."; n=$1; shift; f=build/runs/k3passes_$n.txt; rm -f $f
env "$@" KZ_GPU_PASSES=1.5,4,$f ./build/svc/rsxreplay.exe ${CAP:-build/runs/caps/k3_evacuation.kzc} --height ${H:-2160} --fast --loop ${LOOPS:-400} 2>&1 | grep -a "replay:" | cut -c1-140; head -1 $f
