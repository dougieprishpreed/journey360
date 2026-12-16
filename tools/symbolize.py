"""Names host RVAs from the PC build's crash and trace lines, using the linker map.

usage: python -I tools/symbolize.py <map> <log or RVAs...>
  python -I tools/symbolize.py pc/build/forever360_pc.map work/run/boot1/stderr.log
  python -I tools/symbolize.py pc/build/forever360_pc.map 0x33C17BD 0x2F3C63E

From a log it takes every "rva=0x..." and "exe+0x..." and the hex words after "bt:". Lifted functions are named
func_<guest address>, so a lifted frame reads as its guest function plus the host offset into it.
"""
import bisect, os, re, sys

map_path, args = sys.argv[1], sys.argv[2:]
base = 0x140000000
syms = []
for line in open(map_path, encoding="latin-1"):
    m = re.match(r"\s*([0-9a-fA-F]{4}):([0-9a-fA-F]{8})\s+(\S+)\s+([0-9a-fA-F]{16})\s", line)
    if m:
        syms.append((int(m.group(4), 16) - base, m.group(3)))
    elif "Preferred load address is" in line:
        base = int(line.split()[-1], 16)
syms.sort()
addrs = [s[0] for s in syms]


def name(rva):
    i = bisect.bisect_right(addrs, rva) - 1
    if i < 0:
        return f"0x{rva:X}"
    sym = syms[i][1]
    sym = re.sub(r"^\?(func_[0-9A-F]{8})@@.*", r"\1", sym)  # C++ mangling of the lifted functions
    return f"{sym}+0x{rva - syms[i][0]:X}"


if len(args) == 1 and os.path.exists(args[0]):
    for line in open(args[0], encoding="latin-1"):
        found = re.findall(r"(?:rva=|exe\+)0x([0-9A-Fa-f]+)", line)
        if "bt:" in line:
            found += re.findall(r"\b([0-9A-Fa-f]{5,})\b", line.split("bt:", 1)[1])
        if found:
            print(line.rstrip())
            for f in found:
                print(f"    0x{int(f, 16):X} {name(int(f, 16))}")
else:
    for a in args:
        print(f"{a} {name(int(a, 16))}")
