#!/usr/bin/env bash
# The lifted SPU job images made ready for the scalar pass (round 10; replaces promote_jobs.sh for the jjob_* images):
# every function's registers promoted (tools/promote_regs.py --barrier, none left out for size: the scalar pass brings
# the size back), then the peephole (spu_peephole.py). console/CMakeLists.txt runs spu_scalar.py on the result
# (J360_SPU_SCALAR). Python only, from Git Bash or WSL, about a minute.
#
#   tools/xsdk/prepare_jobs.sh [lifted folder, default work/spu_jobs/lifted]
#
# In place; promote_regs.py keeps the lift beside each file (.prepromote) and starts from that copy each run, so it can
# be run again. After lift_spu_jobs.py --relift, run it again.
set -euo pipefail
cd "$(dirname "$0")/../.."
L=${1:-work/spu_jobs/lifted}
PY=$(command -v python3 || command -v python); "$PY" -c 0 2>/dev/null || PY=python
"$PY" tools/promote_regs.py --barrier "$L"/jjob_*/spu_recomp.c | tail -2
"$PY" tools/xsdk/spu_peephole.py "$L"/jjob_*/spu_recomp.c | tail -2
