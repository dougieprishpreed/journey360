#!/usr/bin/env bash
# journey360 round 8: register promotion for the lifted SPU job images (tools/promote_regs.py --barrier, forever360
# hw58), kept only where the console compiler's code gets smaller. Every function is compiled both ways as the build
# compiles it (tools/spu_lane_rewrite.py, then xsdk GCC -O2 -mcpu=cell, the saturating float header for the images
# that use it), and the functions that grew stay as lifted (promote_regs.py --skip).
#
# usage (in WSL):  promote_jobs.sh [image glob, default jjob_*]
#   in place in work/spu_jobs/lifted/<image>/spu_recomp.c; promote_regs.py keeps the lift beside it (.prepromote) and
#   starts from that copy each run. Undo: py -I tools/promote_regs.py --restore <files>. lift_spu_jobs.py --relift
#   rewrites the lifts (run this again after it). Python steps run one at a time; only the compiles run in parallel.
set -euo pipefail
GLOB=${1:-jjob_*}
# PRM_FLAGS: promote_regs.py's options, default --barrier. Code entered through its own interface (the job managers,
# their bodies and modules, the Edge tasks) takes "--barrier --no-abi": run 126 hung with the policy module promoted
# under the SPU ABI (its stacked bodies then issued zero-size DMAs). Job binaries are self-contained: the ABI form.
PRM_FLAGS=${PRM_FLAGS:---barrier}
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
LIFT=${LIFT:-$ROOT/work/spu_jobs/lifted}
SRC=$ROOT
TMP=/opt/journey360-xsdk/prm
TC=/opt/ctr360-xsdk/toolchain/bin/powerpc-xsdk-elf-
SAT="jjob_00581C80 jjob_00587C00 jjob_0058A300 jjob_0058D280 jjob_00594280 jjob_005E2E00 jjob_005DCA00"
FLAGS="-DF360_CONSOLE=1 -DF360_XSDK=1 -D_GNU_SOURCE -DSPU_VMX_APPROX_DOUBLE=1 -DSPU_VMX_APPROX_FLOAT=1 \
 -I$SRC/console/rehost -I$SRC/console/compat -I$SRC/deps/ps3recomp/include -I$SRC/deps/ps3recomp/runtime/ppu \
 -I$SRC/deps/ps3recomp/runtime/spu -I$SRC/deps/ps3recomp/runtime/memory -I$SRC/deps/ps3recomp/runtime/syscalls \
 -I$SRC/deps/ps3recomp/runtime/platform -isystem /opt/journey360-xsdk/deps/xsdk/include -mcpu=cell -fno-pic -O2 \
 -std=gnu17 -fsigned-char -fno-branch-count-reg -w -include $SRC/console/compat/f360_xsdk.h \
 -fno-delete-null-pointer-checks -fno-strict-aliasing -fwrapv"
mkdir -p "$TMP"
imgs=()
for d in "$LIFT"/$GLOB; do [ -f "$d/spu_recomp.c" ] && imgs+=("$(basename "$d")"); done
echo "${#imgs[@]} images"
# 1. both versions, lane-rewritten as the build does (Python, one at a time)
for i in "${imgs[@]}"; do
	w=$TMP/$i; mkdir -p "$w"; base=$LIFT/$i/spu_recomp.c
	[ -f "$base.prepromote" ] && base=$base.prepromote
	cp "$base" "$w/orig.c"; cp "$base" "$w/prm.c"; cp "$LIFT/$i/spu_recomp.h" "$w/"
	python3 -I "$ROOT/tools/promote_regs.py" $PRM_FLAGS "$w/prm.c" > /dev/null
	rm -f "$w/prm.c.prepromote"
	python3 -I "$ROOT/tools/spu_lane_rewrite.py" "$w/orig.c" "$w/orig.lr.c"
	python3 -I "$ROOT/tools/spu_lane_rewrite.py" "$w/prm.c" "$w/prm.lr.c"
done
# 2. compile both (parallel)
compile() {
	local w=$1 v=$2 i extra=""
	i=$(basename "$w")
	case " $SAT " in *" $i "*) extra="-include $SRC/console/rehost/j360_spu_saturate.h" ;; esac
	${TC}gcc $FLAGS $extra -c "$w/$v.lr.c" -o "$w/$v.o" 2> "$w/$v.err" || echo "compile failed: $w/$v"
}
export -f compile; export FLAGS SRC SAT TC
for i in "${imgs[@]}"; do echo "$TMP/$i orig"; echo "$TMP/$i prm"; done | xargs -P "${JOBS:-6}" -L 1 bash -c 'compile $0 $1'
# 3. per function: keep the promoted form only where it is smaller; then promote in place with that skip list
tot_o=0; tot_b=0
for i in "${imgs[@]}"; do
	w=$TMP/$i
	[ -f "$w/orig.o" ] && [ -f "$w/prm.o" ] || { echo "$i: skipped (no objects)"; continue; }
	${TC}nm -S "$w/orig.o" | awk 'NF == 4 && $3 ~ /[tT]/ {print $4, $2}' | while read -r s h; do echo "$s $((16#$h))"; done | sort > "$w/orig.sz"
	${TC}nm -S "$w/prm.o" | awk 'NF == 4 && $3 ~ /[tT]/ {print $4, $2}' | while read -r s h; do echo "$s $((16#$h))"; done | sort > "$w/prm.sz"
	join "$w/orig.sz" "$w/prm.sz" | awk '$3 > $2 {print $1}' > "$w/skip.txt"
	read -r o b n < <(join "$w/orig.sz" "$w/prm.sz" | awk '{o += $2; b += ($3 < $2 ? $3 : $2); n++} END {print o + 0, b + 0, n + 0}')
	tot_o=$((tot_o + o)); tot_b=$((tot_b + b))
	python3 -I "$ROOT/tools/promote_regs.py" $PRM_FLAGS --skip="$w/skip.txt" "$LIFT/$i/spu_recomp.c" > /dev/null
	echo "$i: $n functions, $(wc -l < "$w/skip.txt") left as lifted, code $o -> $b bytes"
done
echo "total code $tot_o -> $tot_b bytes"
