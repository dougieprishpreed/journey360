"""Attribute RPCS3 SPU cache blocks to the binaries that contain them (raw byte search).

usage: python tools/spu_cache_owner.py --cache a.dat [--cache b.dat ...] --bin name=path [--bin ...] [--out report.json]

A block is attributed to the first binary whose bytes contain it. Blocks of
fewer than 4 instructions are skipped (too likely to match by chance). Also
reports, per owner, the LS address span the blocks cover, which approximates
the size of the code that actually ran.
"""
import argparse, json, struct, collections

ap = argparse.ArgumentParser()
ap.add_argument("--cache", action="append", required=True)
ap.add_argument("--bin", action="append", required=True)
ap.add_argument("--out")
a = ap.parse_args()

bins = []
for spec in a.bin:
    name, path = spec.split("=", 1)
    bins.append((name, open(path, "rb").read()))

blocks = {}
for path in a.cache:
    d = open(path, "rb").read()
    pos = 0
    while pos + 8 <= len(d):
        crc, size, addr = struct.unpack_from(">HHI", d, pos)
        pos += 8
        if addr + size * 4 > 256 * 1024:
            break
        data = d[pos:pos + size * 4]
        pos += size * 4
        if size >= 4 and data[:4] != b"\0\0\0\0":
            blocks[(addr, data)] = 1

owners = collections.defaultdict(list)
for addr, data in blocks:
    who = "?"
    for name, b in bins:
        if b.find(data) >= 0:
            who = name
            break
    owners[who].append((addr, len(data)))

report = {}
print(f"{len(blocks)} blocks (>=4 instructions)")
for who, lst in sorted(owners.items(), key=lambda kv: -len(kv[1])):
    covered = set()
    for addr, n in lst:
        covered.update(range(addr // 4, (addr + n) // 4))
    lo = min(x for x, _ in lst)
    hi = max(x + n for x, n in lst)
    report[who] = {"blocks": len(lst), "unique_code_kb": round(len(covered) * 4 / 1024, 1),
                   "ls_lo": hex(lo), "ls_hi": hex(hi)}
    print(f"  {who:22s} {len(lst):5d} blocks  {len(covered)*4/1024:7.1f} KB distinct code  LS {lo:#07x}-{hi:#07x}")
if a.out:
    json.dump(report, open(a.out, "w"), indent=1)
