#!/usr/bin/env bash
# The console's memory code (console/platform/rehost_xsdk.c and console/rehost/j360_pager.c) on a stand-in for the Xbox 360
# kernel (mock_kernel.c), as a 32-bit PowerPC program under qemu-ppc: its boot self-tests, then ten threads, a write tracker,
# file reads and graphics blocks on 162 MB of checked data in less memory than that needs.
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/pager_test/run.sh        the short set, about a minute
#   ... run.sh one <MB> <percent of kernel calls refused> <seconds> [MOCK_BREAK]            one run, its log on stdout
# What it can't show: the real scheduler and TLB, timing, and whether the kernel does what mock_kernel.c does (its rules
# are the ones the boots' logs showed: read-only pages take writes, 64 KB-page reservations with no address from 0x43000000).
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); R=$H/../..; X=${XSDK:-/opt/journey360-xsdk/deps/xsdk}/include; O=${OUT:-/tmp/pager_test}; mkdir -p "$O"
C=powerpc-linux-gnu-gcc-14
# qemu's timebase is the PC's cycle counter: a millisecond's ticks measured first, the stops' limits made longer
cat > "$O/tb.c" <<'C'
#include <stdio.h>
#include <time.h>
int main(void) { unsigned a, b; struct timespec q = { 0, 200000000 }; __asm__ volatile("mftb %0" : "=r"(a)); nanosleep(&q, 0); __asm__ volatile("mftb %0" : "=r"(b)); printf("%u\n", (b - a) / 200); }
C
$C -static -o "$O/tb" "$O/tb.c"; TB=$(qemu-ppc "$O/tb")
sed -e 's/4 \* 49875, WORLD_HOLD = 50 \* 49875/20 * MOCK_TB_MS, WORLD_HOLD = 200 * MOCK_TB_MS/' \
	-e 's/49875u/(uint32_t)MOCK_TB_MS/; s/49\.875/(MOCK_TB_MS \/ 1000.0)/g' "$R/console/platform/rehost_xsdk.c" > "$O/rehost_xsdk.c"
grep -q "WORLD_HOLD = 200" "$O/rehost_xsdk.c" || { echo "the stops' limits were not found in rehost_xsdk.c"; exit 1; }
G="$C -O2 -g -w -std=gnu17 -fpermissive -fno-strict-aliasing -ffunction-sections -fdata-sections -D_GNU_SOURCE -DF360_CONSOLE=1 -DF360_XSDK=1 -DMOCK_TB_MS=$TB -I$H -I$R/console/rehost -I$R/console/platform -I$R/deps/ps3recomp/include -I$R/deps/ps3recomp -I$R/deps/ps3recomp/runtime/memory"
$G -I"$X" -c "$O/rehost_xsdk.c" -o "$O/r.o"; $G -c "$R/console/rehost/j360_pager.c" -o "$O/p.o"
$G -c "$H/mock_kernel.c" -o "$O/k.o"; $G -c "$H/mock_main.c" -o "$O/m.o"
$C -static -no-pie -Wl,--gc-sections -Wl,-Ttext-segment=0x82000000 -Wl,--unresolved-symbols=ignore-all -o "$O/mock" "$O"/[rpkm].o -lpthread -lm
if [ "${1:-}" = one ]; then MOCK_MB=$2 MOCK_FAIL=$3 MOCK_BREAK=${5:-0} exec qemu-ppc "$O/mock" "$4"; fi
fail=0
run() { # name MB refused% seconds break
	MOCK_MB=$2 MOCK_FAIL=$3 MOCK_BREAK=$5 timeout 110 qemu-ppc "$O/mock" "$4" > "$O/$1.txt" 2>&1 || echo "rc $?" >> "$O/$1.txt.rc"
	echo "$1: $(tail -1 "$O/$1.txt" | cut -c1-330)"
}
rm -f "$O"/*.rc
run roomy 350 0 8 0 & run tight 300 0 6 0 & run refused 310 2 6 0 & run unheld 290 0 8 6 & wait
ls "$O"/*.rc > /dev/null 2>&1 && { echo FAILED; exit 1; }
echo ok
