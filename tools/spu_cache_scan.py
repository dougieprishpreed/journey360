"""Summarise RPCS3 SPU cache files (spu-*-v1-tane.dat) and match their blocks
against known SPU images.

usage: python tools/spu_cache_scan.py <cache.dat> [--image name=path.elf ...] [--dump out.json]

Cache record (RPCS3 spu_cache::add): be u16 crc, be u16 size (words), be u32 LS
address, then size big-endian instruction words. Each record is one compiled
block or function RPCS3 saw executing, at its local-store address.
"""
import argparse, json, struct, collections

ap = argparse.ArgumentParser()
ap.add_argument("cache", nargs="+")
ap.add_argument("--image", action="append", default=[], help="name=path to SPU ELF")
ap.add_argument("--dump")
a = ap.parse_args()


def load_elf_ls(path):
    """Return {ls_addr: word} for PT_LOAD segments of a 32-bit BE SPU ELF."""
    d = open(path, "rb").read()
    phoff, = struct.unpack_from(">I", d, 0x1C)
    phentsize, phnum = struct.unpack_from(">HH", d, 0x2A)
    ls = bytearray(256 * 1024)
    lo, hi = 1 << 30, 0
    for i in range(phnum):
        p_type, off, vaddr, paddr, filesz, memsz, flags, align = struct.unpack_from(">8I", d, phoff + i * phentsize)
        if p_type != 1 or filesz == 0:
            continue
        ls[vaddr:vaddr + filesz] = d[off:off + filesz]
        lo, hi = min(lo, vaddr), max(hi, vaddr + filesz)
    return bytes(ls), lo, hi


images = {}
for spec in a.image:
    name, path = spec.split("=", 1)
    images[name] = load_elf_ls(path)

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
        if not size or data[:4] == b"\0\0\0\0":
            continue
        blocks[(addr, data)] = path

print(f"{len(blocks)} distinct cached blocks")
owner = collections.Counter()
owner_words = collections.Counter()
unmatched = []
for (addr, data) in blocks:
    hit = None
    for name, (ls, lo, hi) in images.items():
        if ls[addr:addr + len(data)] == data:
            hit = name
            break
    owner[hit or "?"] += 1
    owner_words[hit or "?"] += len(data) // 4
    if not hit:
        unmatched.append((addr, data))
for k in owner:
    print(f"  {k:12s} {owner[k]:6d} blocks {owner_words[k]*4/1024:9.1f} KB of code (blocks overlap)")

# Group unmatched blocks into clusters by address range to estimate distinct programs.
by_range = collections.Counter()
for addr, data in unmatched:
    by_range[addr >> 12] += 1
print("unmatched blocks by 4 KB LS page:", sorted(by_range.items())[:64])
if a.dump:
    json.dump([{"addr": addr, "words": len(data) // 4, "hex": data[:64].hex()} for addr, data in unmatched],
              open(a.dump, "w"), indent=0)
