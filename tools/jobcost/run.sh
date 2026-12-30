#!/usr/bin/env bash
# Replays recorded jobs on the test host and costs them for the Xenon (xenon_cost.c), one process an image, six at once.
#   wsl.exe -d CTR360-XSDK --exec bash .../tools/jobcost/run.sh <recording> <name> [images "38 8 27"|all] [VAR=value ...]
# F360_BIN=<binary>: another build than build-linux64/f360. Results: work/jobcost/<name>/img<N>.{cost,log}; a summary here.
set -uo pipefail
REC=${1:?recording}; NAME=${2:?name}; IMGS=${3:-all}; shift 3 || shift $#
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
Q=/opt/journey360-xsdk/qemu-plugin; OUT="$ROOT/work/jobcost/$NAME"; mkdir -p "$OUT"
SO="$Q/libxenon_cost.so"
if [ ! -f "$SO" ] || [ "$ROOT/tools/jobcost/xenon_cost.c" -nt "$SO" ]; then
	gcc -O2 -shared -fPIC -Wall -Wno-misleading-indentation -o "$SO" "$ROOT/tools/jobcost/xenon_cost.c" -I"$Q/src/qemu-10.0.13+ds/include/qemu" $(pkg-config --cflags --libs glib-2.0) || exit 1
fi
BIN="$Q/bin-$NAME"; cp "${F360_BIN:-/opt/journey360-xsdk/build-linux64/f360}" "$BIN"; trap 'rm -f "$BIN"' EXIT
MARK=0x$(powerpc64-linux-gnu-nm "$BIN" | awk '$3=="j360_job_mark"{print $1}')
if [ "$IMGS" = all ]; then
	IMGS=$(python3 -I - "$REC" <<'PY'
import struct,sys
d=open(sys.argv[1],'rb').read(); o=0; s=set()
while o+48<=len(d):
    h=struct.unpack_from('>12I',d,o)
    if h[0]!=0x4A524543 or o+48+h[7]*300>len(d): break
    s.add(h[1]); o+=48+h[7]*300
print(*sorted(s))
PY
)
fi
one() {
	local i=$1; shift
	cd "$OUT"
	env "$@" J360_JOB_REPLAY="$REC" J360_JOB_IMG="$i" timeout "${JOB_TIMEOUT:-240}" "$Q/build/qemu-ppc64" -cpu power9 -d plugin \
		-plugin "$SO,mark=$MARK,top=${TOP:-14},lines=${LINES_:-20},l2=${L2:-512},out=$OUT/img$i.cost" "$BIN" "$ROOT/work/elf/EBOOT.elf" "$ROOT/work/rehost/rehost.bin" \
		"$ROOT/work/root_fit" 60 > "$OUT/img$i.log" 2>&1 || echo "img $i: exit $?"
}
n=0
for i in $IMGS; do one "$i" "$@" & n=$((n + 1)); [ $((n % ${PAR:-6})) = 0 ] && wait; done; wait
for i in $IMGS; do head -1 "$OUT/img$i.cost" 2>/dev/null; done
for i in $IMGS; do grep -a "jobrep\] [0-9]* jobs" "$OUT/img$i.log" | sed "s/^/img $i /"; done | awk '{j+=$4; e+=$6} END{print j" jobs replayed, "e" the same to the byte"}'
