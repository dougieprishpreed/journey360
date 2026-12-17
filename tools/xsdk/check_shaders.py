#!/usr/bin/env python3
"""forever360: which of the game's RSX programs the console's shader compiler (xost, through vulkan4xenon) takes.

Input: a PS3RECOMP_SPIRV_CACHE folder from a PC run with F360_RSX=vulkan (deps/ps3recomp/libs/video/
rsx_shader_spirv.cpp: 13 header words, the key -- stage digit then the HLSL text -- and the SPIR-V words, all little
endian). Each shader goes through vulkan4xenon's tools/build_shaders.py lower(), as the bundle build does.
Writes <out>/NNNN.{vert,frag}.spv and .hlsl, and prints one line a shader and the refusals by reason.

    python3 tools/xsdk/check_shaders.py <cache dir> <out dir> [--v4x DIR] [--xost DIR]
"""
import argparse
import collections
import io
import struct
import sys
from contextlib import redirect_stderr
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument("cache", type=Path)
ap.add_argument("out", type=Path)
ap.add_argument("--v4x", type=Path, default=Path("/opt/forever360-xsdk/deps/vulkan4xenon"))
ap.add_argument("--plain", action="store_true", help="the cache dir holds bare NNNN.{vert,frag}.spv files")
ap.add_argument("--xost", type=Path, default=Path("/opt/forever360-xsdk/deps/xsdk/xenos-toolchain"))
ap.add_argument("--optimize", action="store_true", help="xost's optimiser on, as vulkan4xenon compiles on the console")
args = ap.parse_args()

sys.path.insert(0, str(args.v4x / "tools"))
import build_shaders  # noqa: E402

args.out.mkdir(parents=True, exist_ok=True)
reasons = collections.Counter()
ok = 0
rows = []
for i, f in enumerate(sorted(args.cache.glob("*.spv"))):
    d = f.read_bytes()
    if args.plain:
        name = f.name[:-4]
        spirv = d
        err = io.StringIO()
        try:
            with redirect_stderr(err):
                build_shaders.lower(args.xost, spirv, Path(name + ".spv"), optimize=args.optimize)
            ok += 1
            rows.append(f"ok      {name}")
        except SystemExit as e:
            msg = str(e).split("xost didn't compile it: ", 1)[-1]
            reasons[msg[:90]] += 1
            rows.append(f"REFUSED {name}  {msg[:300]}")
        continue
    hdr = struct.unpack_from("<13I", d, 0)
    if hdr[0] != 0x56505352:
        print(f"{f.name}: not a cache file")
        continue
    key_len, nwords = hdr[11], hdr[12]
    key = d[52:52 + key_len].decode("latin-1")
    spirv = d[52 + key_len:52 + key_len + 4 * nwords]
    stage = "vert" if key[0] in "0x" else "frag"   # journey360: Xenos mode keys are 'x' and 'y'
    name = f"{i:04d}.{stage}"
    (args.out / f"{name}.spv").write_bytes(spirv)
    (args.out / f"{name}.hlsl").write_text(key[1:])
    err = io.StringIO()
    try:
        with redirect_stderr(err):
            build_shaders.lower(args.xost, spirv, Path(name + ".spv"), optimize=args.optimize)
        ok += 1
        rows.append(f"ok      {name}  {f.name}  {len(key) - 1} HLSL bytes")
    except SystemExit as e:
        msg = str(e).split("xost didn't compile it: ", 1)[-1]
        reasons[msg.split(":")[0][:90]] += 1
        rows.append(f"REFUSED {name}  {f.name}  {msg[:200]}")
    except Exception as e:  # xost internals
        reasons[f"{type(e).__name__}: {str(e)[:80]}"] += 1
        rows.append(f"ERROR   {name}  {f.name}  {type(e).__name__}: {str(e)[:200]}")
print("\n".join(rows))
print(f"\n{ok} of {len(rows)} compile for the console")
for r, n in reasons.most_common():
    print(f"  {n:4d}  {r}")
