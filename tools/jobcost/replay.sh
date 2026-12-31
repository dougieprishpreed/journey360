#!/usr/bin/env bash
# Costs the renderer for the Xenon: a capture (RSX_REPLAY_CAPTURE) replayed on ppc64 with a Vulkan that does nothing
# (tools/xsdk/build_replay_cost.sh), a few frames under xenon_cost.c, the FIFO walk's thread and the backend's worker.
#   replay.sh <capture> <name> <first>-<last> [VAR=value ...]      results: work/jobcost/<name>/{walk,worker}.cost
set -uo pipefail
CAP=${1:?capture}; NAME=${2:?name}; FL=${3:?frames}; shift 3
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
Q=/opt/journey360-xsdk/qemu-plugin; OUT="$ROOT/work/jobcost/$NAME"; mkdir -p "$OUT"; SO="$Q/libxenon_cost.so"
if [ ! -f "$SO" ] || [ "$ROOT/tools/jobcost/xenon_cost.c" -nt "$SO" ]; then
	gcc -O2 -shared -fPIC -Wall -Wno-misleading-indentation -o "$SO" "$ROOT/tools/jobcost/xenon_cost.c" -I"$Q/src/qemu-10.0.13+ds/include/qemu" $(pkg-config --cflags --libs glib-2.0) || exit 1
fi
BIN=${REPLAY_BIN:-/opt/journey360-xsdk/replay/rsx_replay_cost}
MARK=0x$(powerpc64-linux-gnu-nm "$BIN" | awk '$3=="j360_job_mark"{print $1}')
F=${FL%-*}; L=${FL#*-}
one() {
	local w=$1; shift
	mkdir -p "/opt/journey360-xsdk/replay/c$w"
	env PS3RECOMP_VK_XENOS=1 J360_FP16_TARGETS=8 F360_RENDER_ROWS=672 VK_DRAW_BATCH=1 F360_VK_RINGS=4,1,0.25,2 J360_REPLAY_SKIPTO=$((F - ${WARM:-6})) J360_REPLAY_COST=$FL J360_REPLAY_STOP=$((L + 1)) "$@" \
		timeout 600 "$Q/build/qemu-ppc64" -cpu power9 -d plugin \
		-plugin "$SO,mark=$MARK,top=${TOP:-40},lines=${LINES_:-60000},l2=${L2:-512},other=$([ $w = worker ] && echo 1 || echo 0),out=$OUT/$w.cost" \
		"$BIN" "$CAP" "/opt/journey360-xsdk/replay/c$w" 100000 > "$OUT/$w.log" 2>&1 || echo "$w: exit $?"
}
one walk "$@" & one worker "$@" & wait
for w in walk worker; do
	awk '/^ +[0-9.]+% [0-9a-f]+ /{print $2}' "$OUT/$w.cost" | addr2line -a -f -i -e "$BIN" > "$OUT/$w.lines" &
done; wait
head -1 "$OUT/walk.cost" "$OUT/worker.cost"
