"""Lifts Journey's SPURS job binaries (Sony "JOBCRT Ver13" jobs linked into the EBOOT) for ps3recomp.

Carried over from forever360 (Katamari Forever, "JOBCRT Ver11"); the job layout is the same.

usage: python -I tools/lift_spu_jobs.py <EBOOT.elf> <out dir>   (default work/spu_jobs; game-derived, not committed)

ps3recomp's PORT_SPU_INPUTS finds the EBOOT's embedded SPU ELFs, but a SPURS job binary is a raw image: its own
entry code at offset 0 (four `ila` signature words, then the CRT entry stubs), "JOBCRT VerNN" at +0x30. The
runtime loads a job at LS 0 and finds its lifted code by the FNV-1a-64 fingerprint of its sizeBinary bytes
(runtime/spu/spu_workload.c, spu_workload_dispatch_job). So for each job this
  1. finds the binary (the string's offset - 0x30) and its size (a (binary, size) word pair in the data segment),
  2. wraps it as an SPU ELF at base 0, entry 0 (ps3recomp tools/wrap_spu_elf.py) in <out>/images,
  3. lifts them with ps3recomp's build_spu_workloads.py into <out>/lifted and <out>/spu_jobs.c,
  4. adds a registration under each job's raw-binary fingerprint, the one job dispatch computes.
Also workload 0's job bodies (position-independent, --reloc), the WWS job manager's image id and the Edge Post stage;
--keep-lifts lifts only images without a lift. Then run tools/xsdk/promote_jobs.sh (in WSL) for register promotion.
"""
import os, re, struct, subprocess, sys

here = os.path.dirname(os.path.abspath(__file__))
sdk_tools = os.path.join(here, "..", "deps", "ps3recomp", "tools")
sys.path.insert(0, sdk_tools)
from wrap_spu_elf import wrap  # noqa: E402

# hw21: lifted with --merge-chunks unless --no-merge-chunks: each run of chunks between call targets becomes one C
# function with gotos, where a chunk per branch target returned to the trampoline at every branch (each loop's back
# edge a lookup and an indirect call; on xsdk the trampoline's thread-local is emutls). Every chunk stays registered.
merge = "--no-merge-chunks" not in sys.argv
# round 8: --keep-lifts lifts only images without a lift yet (new job bodies), instead of re-lifting all of them
relift = "--keep-lifts" not in sys.argv
args = [a for a in sys.argv[1:] if not a.startswith("--")]
elf_path = args[0]
out = args[1] if len(args) > 1 else os.path.join(here, "..", "work", "spu_jobs")
d = open(elf_path, "rb").read()
phoff = struct.unpack(">Q", d[0x20:0x28])[0]
phnum = struct.unpack(">H", d[0x38:0x3A])[0]
segs = []
for i in range(phnum):
    t, fl, off, va, pa, fs, ms, al = struct.unpack(">IIQQQQQQ", d[phoff + i * 56:phoff + i * 56 + 56])
    if t == 1:
        segs.append((va, off, fs))


def to_va(fo):
    for va, off, fs in segs:
        if off <= fo < off + fs:
            return va + fo - off


def to_fo(va):
    for sva, off, fs in segs:
        if sva <= va < sva + fs:
            return off + va - sva


def fnv1a64(b):
    h = 1469598103934665603
    for x in b:
        h = ((h ^ x) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


# journey360: "JOBCRT Ver13" heads each job; a bare "JOBCRT Ver" (no digits) is the job's trailer, not a start.
starts = sorted(to_va(m.start() - 0x30) for m in re.finditer(rb"JOBCRT Ver1[0-9]", d))
# Sizes: every aligned (start, size) word pair in the data segment that names a job start.
data_va, data_off, data_fs = max(segs, key=lambda s: s[0])
sizes = {}
for o in range(data_off, data_off + data_fs - 8, 4):
    a, s = struct.unpack(">II", d[o:o + 8])
    if a in starts and 0x100 <= s <= 0x40000 and s % 16 == 0 or (a in starts and 0x100 <= s <= 0x40000):
        sizes.setdefault(a, set()).add(s)
os.makedirs(os.path.join(out, "images"), exist_ok=True)
jobs = []
for a in starts:
    cand = sorted(sizes.get(a, ()))
    hdr_sizes = []
    if not cand:
        # journey360: no (binary, size) pairs in the data (the game builds its descriptors at run time). The Ver13
        # header holds two sizes after "JOBCRT Ver13\0\0" (+0x3C, +0x40): the image with its bss and without it
        # (0x1D00 and 0x1B20 for the first job). sizeBinary is one of them; both fingerprints are registered.
        h0, h1 = struct.unpack(">II", d[to_fo(a) + 0x3C:to_fo(a) + 0x44])
        hdr_sizes = sorted({x for x in (h0, h1) if 0x100 <= x <= 0x40000})
        cand = hdr_sizes[-1:]
    if not cand:
        print(f"job 0x{a:08X}: no size found in the data segment or the header, skipped")
        continue
    # A job descriptor holds sizeBinary in 16-byte units, and the runtime fingerprints sizeBinary << 4 bytes: the
    # table's size rounded up to 16, padding included (0x5888 in the table is a 0x5890-byte image at dispatch).
    size = (cand[0] + 15) & ~15
    raw = d[to_fo(a):to_fo(a) + size]
    name = f"jjob_{a:08X}"
    open(os.path.join(out, "images", name + ".elf"), "wb").write(wrap(raw, base=0, entry=0))
    jobs.append((name, a, size, fnv1a64(raw)))
    for hs in hdr_sizes:
        hs = (hs + 15) & ~15
        if hs != size:
            jobs.append((name, a, hs, fnv1a64(d[to_fo(a):to_fo(a) + hs])))
    print(f"job 0x{a:08X}: 0x{size:X} bytes{' (other sizes ' + str([hex(c) for c in cand[1:]]) + ')' if len(cand) > 1 else ''}"
          f", fingerprint 0x{fnv1a64(raw):016X}")

# journey360: the SPURS policy modules the game adds with cellSpursAddWorkload[WithAttribute] (raw images in its data,
# run at LS 0xA00 by spu_run_policy_module; found by the same fingerprint of their sizePm bytes): 0x672F80 (2,560 bytes,
# workload 0) and the WWS job manager 0x6CD100 (12,160 bytes, "Wws_Job"/"BrBDblBufWrkld", the sound engine's).
PMS = [(0x00672F80, 2560), (0x006CD100, 12160)]
for a, size in PMS:
    raw = d[to_fo(a):to_fo(a) + size]
    name = f"jpm_{a:08X}"
    open(os.path.join(out, "images", name + ".elf"), "wb").write(wrap(raw, base=0xA00, entry=0xA00))
    jobs.append((name, a, size, fnv1a64(raw)))
    print(f"policy module 0x{a:08X}: 0x{size:X} bytes at LS 0xA00, fingerprint 0x{fnv1a64(raw):016X}")

# journey360: workload 0's policy module (0x672F80) DMAs job bodies straight from the EBOOT's data to LS 0x1400 and
# branches to them (seen: 0x68CE10, 0x68D910). Each body follows a 16-byte header (0x80, its size, <n>, -1). They are
# lifted at 0x1400 and registered by their source address (spu_overlay_register_region), so the GET that loads one
# makes its lift resident; without that, every one ran in the SPU interpreter. Round 8: the third word is not always
# 0x90 (also 0x3C0, 0x1E8, 0x710, 0x1390, 0x16A8: 18 bodies of up to 27 KB, such as 0x69D990, that the test host's
# SPU_INTERP_STATS showed running interpreted, ~10 M SPU instructions a frame at the title).
OVL_LSA = 0x1400
ovls = []
body_roots = {}
for o in range(0, len(d) - 16, 16):
    h0, size, h2, h3 = struct.unpack_from(">IIII", d, o)
    if h3 == 0xFFFFFFFF and h0 == 0x80 and 0x10 <= h2 < 0x10000 and 0x80 <= size < 0x3E000 - OVL_LSA:
        a = to_va(o) + 16
        if a is None or a < 0x600000:
            continue
        name = f"jovl_{a:08X}"
        # round 8: the policy module enters a body at its header's third word - 0x80 (+0x10 past the signature for
        # h2 0x90; 0x673F10, h2 0x710, at +0x690: test host run 128's SPU_OVL_LOG). Lifted from there, +0 kept too.
        ent = h2 - 0x80 if 0 <= h2 - 0x80 < size else 0
        open(os.path.join(out, "images", name + ".elf"), "wb").write(
            wrap(d[o + 16:o + 16 + size], base=OVL_LSA, entry=OVL_LSA + ent))
        ovls.append((name, a, size, OVL_LSA))
        if ent:
            body_roots[name] = [OVL_LSA]
print(f"{len(ovls)} job bodies for workload 0's policy module, lifted at LS 0x{OVL_LSA:X}")
# round 8: the Edge Post stage (console/rehost/rehost.c rh_game_patches): Edge/PostTask GETs 0x4410 bytes from
# 0x5F9380 (a 0x30-byte header, then code) to LS 0x5C00, right after its own image, and calls 0x5C30. It ran in the
# SPU interpreter. Skipped by default with the scene copy on the GPU; J360_EDGE_POST=1 runs it, now lifted.
for a, size, lsa, entry in [(0x005F9380, 0x4410, 0x5C00, 0x5C30)]:
    if to_fo(a) is None or d[to_fo(a) + 0x14:to_fo(a) + 0x18] != struct.pack(">I", 0x22D8):
        print(f"stage 0x{a:08X}: not the expected header, skipped")
        continue
    name = f"jstg_{a:08X}"
    open(os.path.join(out, "images", name + ".elf"), "wb").write(
        wrap(d[to_fo(a):to_fo(a) + size], base=lsa, entry=entry))
    ovls.append((name, a, size, lsa))
    print(f"Edge Post stage 0x{a:08X}: 0x{size:X} bytes at LS 0x{lsa:X}, entry 0x{entry:X}")

reg = os.path.join(out, "spu_jobs.c")
# round 8: tools/xsdk/promote_jobs.sh promotes the lifts in place and keeps each lift beside it (.prepromote), which
# promote_regs.py starts from on every run. A lift rewritten here makes that copy stale: drop it (run promote_jobs.sh
# again after this).
lifted_dir = os.path.join(out, "lifted")
if os.path.isdir(lifted_dir):
    for img in os.listdir(lifted_dir):
        c = os.path.join(lifted_dir, img, "spu_recomp.c")
        if os.path.exists(c + ".prepromote") and (relift or not os.path.exists(c)):
            os.remove(c + ".prepromote")
# round 8: entries the lifter's analysis misses (reached through tables or by the policy module at an offset), named
# by the test host's SPU_OVL_LOG=1 ("[spu-ovl-log] relocatable miss: image N entry 0x...", canonical addresses) and
# SPU_INTERP_STATS's entry list. Images listed here are lifted again whatever --keep-lifts says.
EXTRA_FUNCS = {
    # the WWS job manager: 0xA2C is its interrupt handler (reached by no branch: ps3recomp's own example), 0xA68 and
    # 0x32D0 the points it resumes at (run 128: 43,556 and 9,702 interpreter entries a minute)
    "jpm_006CD100": [0xA2C, 0xA68, 0x32D0],
}
EXTRA_FUNCS.update(body_roots)
# a second entry the policy module calls in body 0x673F10 (+0x3F0; run 129)
EXTRA_FUNCS["jovl_00673F10"] = sorted(set(EXTRA_FUNCS.get("jovl_00673F10", []) + [0x17F0]))
for img in EXTRA_FUNCS:
    c = os.path.join(out, "lifted", img, "spu_recomp.c")
    if not relift and os.path.exists(c):
        os.remove(c)
        if os.path.exists(c + ".prepromote"):
            os.remove(c + ".prepromote")
extra_args = []
for img, addrs in EXTRA_FUNCS.items():
    extra_args += ["--extra-funcs", f"{img}=" + ",".join(f"0x{a:X}" for a in addrs)]
r = subprocess.run([sys.executable, "-I", os.path.join(sdk_tools, "build_spu_workloads.py"),
                    "--images", os.path.join(out, "images"), "--lifted", os.path.join(out, "lifted"),
                    "--out", reg, "--register-fn", "j360_spu_jobs_register", "--constructor",
                    "--title", "Journey SPURS jobs", "--reloc", "jovl_*"] + extra_args + (["--relift"] if relift else [])
                   + (["--merge-chunks"] if merge else []),
                   capture_output=True, text=True)
sys.stdout.write(r.stdout[-3000:])
if r.returncode != 0:
    sys.stderr.write(r.stderr[-3000:])
    sys.exit("build_spu_workloads.py failed")

text = open(reg, encoding="latin-1").read()
added = 0
aliased = set()
for name, a, size, fp in jobs:
    m = re.search(r"spu_workload_register_img\(0x[0-9A-F]+ULL, (\w+), (\d+), \"(\w*" + name + r"\w*)\"\);", text)
    if not m:
        print(f"{name}: no registration found in {reg}")
        continue
    line = (f'    spu_workload_register_img(0x{fp:016X}ULL, {m.group(1)}, {m.group(2)}, "{name}.raw");'
            f"  /* raw image, 0x{size:X} bytes at 0x{a:08X} (journey360) */\n")
    if name not in aliased and not name.startswith("jpm_"):
        # spu_workload.c spu_workload_find_ea: the binary by its address, for sizes built at run time (run51)
        aliased.add(name)
        line += f'    spu_workload_alias_ea(0x{a:08X}u, {m.group(1)}, {m.group(2)}, "{name}");\n'
    text = text.replace(m.group(0) + "\n", m.group(0) + "\n" + line, 1)
    added += 1
ovl_added = 0
for name, a, size, lsa in ovls:
    m = re.search(r"spu_workload_register_img\(0x[0-9A-F]+ULL, (\w+), (\d+), \"(\w*" + name + r"\w*)\"\);", text)
    if not m:
        print(f"{name}: no registration found in {reg}")
        continue
    # Round 8: workload 0's bodies are position-independent. The policy module stacks one or more of them after the
    # main body (0x673F10 at LS 0x2540 or 0x2570 behind 0x685410's 0xE20 bytes; 0x676710 and 0x676210 at 0x40B0 and
    # on), so they are lifted with --reloc at canon 0x1400 and dispatched at placement - 0x1400. Placed lifts ran
    # the wrong function where a placement's offset hit one (test host run 123: the module branched to 0) or missed
    # and went to the interpreter. The Edge Post stage always loads at 0x5C00 (placed).
    if name.startswith("jovl_"):
        line = (f"    spu_overlay_register_region_reloc(0x{a:08X}u, 0x{size:X}u, 0x{lsa:X}u, {m.group(2)});"
                f"  /* body at 0x{a:08X}, lifted at LS 0x{lsa:X}, placed anywhere (journey360) */\n")
    else:
        line = (f"    spu_overlay_register_region(0x{a:08X}u, 0x{size:X}u, {m.group(2)});"
                f"  /* code at 0x{a:08X} -> LS 0x{lsa:X} (journey360) */\n")
    text = text.replace(m.group(0) + "\n", m.group(0) + "\n" + line, 1)
    ovl_added += 1
if ovl_added:
    text = re.sub(r"^#include", "void spu_overlay_register_region(unsigned content_ea, unsigned span, int image_id);\n"
                  "void spu_overlay_register_region_reloc(unsigned content_ea, unsigned span, unsigned canon, int image_id);\n#include",
                  text, count=1, flags=re.M)
# spu_workload_alias_ea: declared in spu_workload.h, which the registry includes
print(f"{ovl_added} overlay regions registered")
# round 8: the WWS job manager's image id for console/rehost/j360_hle.c (ids follow the images' order, so new job
# bodies move it)
m = re.search(r'spu_workload_register_img\(0x[0-9A-F]+ULL, \w+, (\d+), "jpm_006CD100"\);', text)
if not m:
    sys.exit("jpm_006CD100's registration not found")
text += f"\n/* the WWS job manager's image id (console/rehost/j360_hle.c) */\nint j360_wws_pm_image_id = {m.group(1)};\n"
print(f"WWS job manager: image {m.group(1)}")
open(reg, "w", encoding="latin-1", newline="\n").write(text)
print(f"{len(jobs)} jobs lifted, {added} raw-binary registrations added to {reg}")
# forever360's native job rewrites (console/native, tools/native_jobs.py) are Katamari Forever's own: none here yet.
