"""Makes SPU register lane indexing byte-order independent (big-endian hosts: the console, the ppc64 test host).

usage: python -I tools/spu_lane_rewrite.py --in-place <file>...        (ps3recomp's runtime/spu sources)
       python -I tools/spu_lane_rewrite.py <in.c> <out.c>               (a lifted SPU image, at build time)

ps3recomp's u128 keeps each SPU word as a host value (_u32[k] = SPU word k), so within a word the bytes are in
host order. Code written for a little-endian host indexes halfwords and bytes by their little-endian storage
position: _u16[2*i+1] is the high half of word i, a raw _u8[b] is byte b of that storage. With the same word
values on a big-endian host, LE halfword j is BE halfword j^1 and LE byte b is BE byte b^3. Every
_u16[x] / _s16[x] becomes _u16[SPU_H16(x)], and every _u8[x] / _s8[x] becomes _u8[SPU_B8(x)], SPU_W(...) ones
included: SPU_W keeps its little-endian formula on every host, so SPU_B8(SPU_W(P)) is P on big-endian. Both macros
are the identity on little-endian hosts (ps3emu/ps3types.h), so the PC build is unchanged. Already-rewritten
indices are left alone.
"""
import re, sys

PAT = re.compile(r"(?:\.|->)_(u16|s16|u8|s8)\[")


def rewrite(text):
    out, i, n = [], 0, 0
    while True:
        m = PAT.search(text, i)
        if not m:
            out.append(text[i:])
            break
        start = m.end()
        depth, j = 1, start
        while j < len(text) and depth:
            if text[j] == "[":
                depth += 1
            elif text[j] == "]":
                depth -= 1
            j += 1
        idx = text[start:j - 1]
        kind = m.group(1)
        out.append(text[i:start])
        if idx.lstrip().startswith(("SPU_H16(", "SPU_B8(")):
            out.append(idx + "]")
        else:
            macro = "SPU_H16" if kind in ("u16", "s16") else "SPU_B8"
            out.append(f"{macro}({idx})]")
            n += 1
        i = j
    return "".join(out), n


def main():
    args = sys.argv[1:]
    if args and args[0] == "--in-place":
        for path in args[1:]:
            data = open(path, "rb").read().decode("latin-1")
            new, n = rewrite(data)
            if n:
                open(path, "wb").write(new.encode("latin-1"))
            print(f"{path}: {n} indices")
    else:
        src, dst = args
        data = open(src, "rb").read().decode("latin-1")
        new, n = rewrite(data)
        open(dst, "wb").write(new.encode("latin-1"))


main()
