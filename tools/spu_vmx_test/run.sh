#!/usr/bin/env bash
# tools/spu_vmx_test/run.sh (in WSL): the round-10 VMX forms of the SPU helpers against the scalar ones, under qemu.
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
powerpc64-linux-gnu-gcc -mcpu=cell -O2 -static -DSPU_VMX_NO_REDIRECT -DSPU_VMX_APPROX_FLOAT=1 -I"$R/deps/ps3recomp/include" \
	-I"$R/deps/ps3recomp/runtime/spu" "$R/tools/spu_vmx_test/new_ops_test.c" -o "$T/t" -lm
qemu-ppc64 -cpu power9 "$T/t"
