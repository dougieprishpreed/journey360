"""forever360: the programs a console run found missing from its shader pack, out of shader_misses.txt.

shader_misses.txt (console/platform/shader_pack_xsdk.c): "==== <FNV-1a 64 of the key> <stage>" then the HLSL, for
each program the pack lacked (the key is the stage letter, 'x' vertex or 'y' fragment, then the HLSL). Writes each
distinct program once as <out>/<hash>.<x|y>.hlsl, the HLSL exactly as hashed, and checks the hash.

    python -I tools/misses_split.py <shader_misses.txt> <out dir>
"""
import sys
from pathlib import Path

src = Path(sys.argv[1]).read_bytes()
out = Path(sys.argv[2])
out.mkdir(parents=True, exist_ok=True)


def fnv(b):
    h = 0xCBF29CE484222325
    for c in b:
        h = ((h ^ c) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


parts = src.split(b"==== ")
seen = {}
bad = 0
for p in parts[1:]:
    nl = p.index(b"\n")
    head = p[:nl].split()
    want, stage = int(head[0], 16), head[1]
    body = p[nl + 1:]
    # the writer's exact framing is unknown: try the body as is, then without one or two trailing newlines
    for cand in (body, body[:-1], body[:-2], body + b"\n"):
        if fnv(stage + cand) == want:
            seen[want] = (stage, cand)
            break
    else:
        bad += 1
        print(f"no framing reproduces {want:016X} {stage.decode()}")
for h, (stage, text) in sorted(seen.items()):
    (out / f"{h:016X}.{stage.decode()}.hlsl").write_bytes(text)
print(f"{len(seen)} distinct programs written, {bad} entries unmatched")
