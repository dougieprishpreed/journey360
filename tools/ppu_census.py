"""Instruction census of the EBOOT's .text: mnemonic counts, VMX use, and the
instructions whose results differ when PS3 (64-bit mode) code runs on a Xenon
title thread (32-bit mode): record forms, carry users, CTR loops, syscalls.

usage: python tools/ppu_census.py <EBOOT.elf> <ps3recomp dir> <text_va> <text_size> <out.json>
"""
import sys, os, json, struct, collections
elf, repo, va, size, out = sys.argv[1], sys.argv[2], int(sys.argv[3], 16), int(sys.argv[4], 16), sys.argv[5]
sys.path.insert(0, os.path.join(repo, "tools"))
from ppu_disasm import decode  # noqa: E402

d = open(elf, "rb").read()
off = va - 0x10000
cnt = collections.Counter()
for i in range(0, size, 4):
    w, = struct.unpack_from(">I", d, off + i)
    try:
        ins = decode(w, va + i)
        m = ins.mnemonic
    except Exception:
        m = "?"
    cnt[m] += 1
total = sum(cnt.values())
vmx = {k: v for k, v in cnt.items() if k.startswith("v") or k in ("lvx", "stvx", "lvlx", "lvrx", "stvlx", "stvrx", "lvsl", "lvsr", "lvebx", "lvehx", "lvewx", "stvebx", "stvehx", "stvewx", "lvxl", "stvxl", "mfvscr", "mtvscr")}
fp = {k: v for k, v in cnt.items() if k.startswith("f") or k in ("lfs", "lfd", "stfs", "stfd", "lfsx", "lfdx", "stfsx", "stfdx", "lfsu", "lfdu", "stfsu", "stfdu", "stfiwx")}
rec = {k: v for k, v in cnt.items() if k.endswith(".") and not k.startswith("v") and not k.startswith("f") and not k.startswith("st")}
carry = {k: v for k, v in cnt.items() if k.rstrip(".") in ("addc", "adde", "addze", "addme", "subfc", "subfe", "subfze", "subfme", "addic", "subfic", "sradi", "srad", "sraw", "srawi")}
ctr = {k: v for k, v in cnt.items() if k.startswith("bdnz") or k.startswith("bdz")}
sc = {k: v for k, v in cnt.items() if k == "sc"}
res = {"total": total, "unknown": cnt["?"], "vmx_total": sum(vmx.values()), "fp_total": sum(fp.values()),
       "record_total": sum(rec.values()), "carry_total": sum(carry.values()), "ctr_loops": ctr, "sc": sc,
       "vmx": dict(sorted(vmx.items(), key=lambda kv: -kv[1])), "record": dict(sorted(rec.items(), key=lambda kv: -kv[1])),
       "carry": carry, "top": cnt.most_common(60)}
json.dump(res, open(out, "w"), indent=1)
print({k: res[k] for k in ("total", "unknown", "vmx_total", "fp_total", "record_total", "carry_total", "ctr_loops", "sc")})
print("VMX:", list(res["vmx"].items())[:80])
print("record:", list(res["record"].items())[:30])
print("carry:", res["carry"])
