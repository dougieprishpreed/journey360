#!/usr/bin/env bash
# Runs the re-hosted game on the ppc64 test host under qemu-ppc64 (no window, no audio: nothing takes focus).
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/xsdk/run_rehost.sh <name> [seconds] [VAR=value ...]
# Log: journey360/work/run/<name>/rehost.log (stdout and stderr). Game root: work/root (game/NPUA80275 -> work/pkg).
set -uo pipefail
NAME=${1:?name}; SECS=${2:-60}; shift 2 || true
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
OUT="$ROOT/work/run/$NAME"
mkdir -p "$OUT"
cd "$OUT"
GAME="$ROOT/work/root"   # J360_GAME_ROOT=<dir> (one of the VAR=value arguments): another game root
for a in "$@"; do case "$a" in J360_GAME_ROOT=*) GAME="${a#J360_GAME_ROOT=}";; esac; done
# The run's own copy of the binary: a build meanwhile neither disturbs it nor finds the file busy.
BIN="/opt/journey360-xsdk/runbin-$NAME"
cp /opt/journey360-xsdk/build-linux64/f360 "$BIN"
trap 'rm -f "$BIN"' EXIT
env "$@" timeout $((SECS + 20)) qemu-ppc64 -cpu power9 "$BIN" \
	"$ROOT/work/elf/EBOOT.elf" "$ROOT/work/rehost/rehost.bin" "$GAME" "$SECS" \
	> "$OUT/rehost.log" 2>&1
echo "exit $? ($NAME)"
