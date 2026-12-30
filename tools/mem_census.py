#!/usr/bin/env python3
"""A snapshot of the test host's guest memory (qemu-ppc64), page by page: which pages are resident and what they hold.

  mem_census.py <out.npz-like prefix> [pid]        run in WSL as root while tools/xsdk/run_rehost.sh runs

Writes <prefix>.idx (one line a resident 4 KB page: address, kind, crc, zlib size) and prints totals a range:
resident, all zero, one repeated word, a copy of another page, and what the rest packs to (zlib -1, in 64 KB runs).
The guest's memory is identity-mapped, so a guest address is qemu's guest base + address (from /proc/pid/maps)."""
import os, struct, sys, zlib

RANGES = [("eboot", 0x00070000, 0x01000000), ("hle", 0x04000000, 0x08000000), ("spu-ls", 0x08000000, 0x08200000),
          ("scratch", 0x0F800000, 0x0FB00000), ("main-stack", 0x0FB00000, 0x10000000),
          ("user", 0x10000000, 0x1D800000), ("stacks", 0x1D800000, 0x1F800000), ("labels", 0x1F800000, 0x20000000),
          ("rsx", 0xC0000000, 0xCF900000)]
out = sys.argv[1]
pid = sys.argv[2] if len(sys.argv) > 2 else None
if not pid:
    for p in os.listdir("/proc"):
        if p.isdigit():
            try: c = open(f"/proc/{p}/cmdline", "rb").read().split(b"\0")
            except OSError: continue
            if c and c[0].endswith(b"qemu-ppc64") and any(b"journey360" in x for x in c): pid = p
print("pid", pid)
maps = [l.split() for l in open(f"/proc/{pid}/maps")]
segs = [(int(m[0].split("-")[0], 16), int(m[0].split("-")[1], 16), m[1]) for m in maps]
def mapped(a): return any(lo <= a < hi for lo, hi, _ in segs)
base = 0
for cand in [0] + sorted({s[0] & ~0xFFFFFFFF for s in segs} | {s[0] - 0x10000000 for s in segs}):
    if cand >= 0 and all(mapped(cand + r[1]) for r in RANGES): base = cand; break
print("guest base 0x%X" % base)
pm = open(f"/proc/{pid}/pagemap", "rb"); mem = open(f"/proc/{pid}/mem", "rb", 0)
idx = open(out + ".idx", "w"); raw = open(out + ".raw", "wb")
seen = {}
for name, lo, hi in RANGES:
    pm.seek((base + lo) // 4096 * 8)
    ent = struct.unpack("<%dQ" % ((hi - lo) // 4096), pm.read((hi - lo) // 4096 * 8))
    n = zero = same = dup = 0; packed = 0; run = bytearray(); runs = set(); lone = 0; z64 = 0
    per64 = {}
    for i, e in enumerate(ent):
        if not (e >> 62): continue
        a = lo + i * 4096; n += 1
        mem.seek(base + a)
        try: b = mem.read(4096)
        except OSError: continue
        k = a >> 16
        if b.count(0) == 4096: zero += 1; kind = "z"; per64.setdefault(k, []).append(None)
        else:
            c = zlib.crc32(b)
            if b == b[:4] * 1024: same += 1; kind = "w"
            elif (c, b[:64]) in seen: dup += 1; kind = "d%X" % seen[(c, b[:64])]
            else: seen[(c, b[:64])] = a; kind = "p"
            per64.setdefault(k, []).append(b)
        idx.write("%08X %s\n" % (a, kind)); raw.write(struct.pack(">I", a) + b)
    big = 0
    for k, l in per64.items():
        d = b"".join(x for x in l if x)
        if not d: z64 += 1; continue
        big += 1; packed += len(zlib.compress(d, 1))
    print("%-10s resident %6.1f MB  zero %5.1f  one word %5.1f  copies %5.1f  | 64 KB blocks %5.1f MB, all zero %5.1f; packs to %5.1f MB"
          % (name, n / 256, zero / 256, same / 256, dup / 256, len(per64) / 16, z64 / 16, packed / 1048576))
