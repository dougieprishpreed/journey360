"""forever360 (hw56b): hand over lifted SPU job functions to their native versions (console/native/f360_native_jobs.c).

usage: python -I tools/native_jobs.py [<lifted jobs dir>]   (default work/spu_jobs/lifted; tools/lift_spu_jobs.py runs it)

Each replaced function's lifted definition is renamed <name>_lifted, so every call site, the job's address table and
the dispatcher reach the native function of the original name, which can still call the lifted one (F360_NATIVE_JOBS=0
or 2). Idempotent. A function listed here must be defined in f360_native_jobs.c, and the reverse."""
import os, re, sys

NATIVE = {
    "kfjob_00541900": ["00003D38", "00003FD8", "00003558", "00003518", "00000920", "00000900", "00000798",
                       "00001730", "00001CA8", "00001D28", "00001BB0", "00001C20", "00003A80", "00001D80", "00001DF0",
                       "00000FD0", "00000F90", "00000DA8", "00000E10",
                       "000007B8", "00000810", "00000978",
                       "000040A0", "00002B18"],
    "kfjob_00547200": ["00000A40", "00000B68", "000014D8", "000016B0"],
    "kfjob_00538D80": ["000007B0"],
}
# A native block (an entry of its own in the lifted code) whose code a function also has inline, under a label: the
# function goes to the block function at the label, (job, function, block).
REDIRECT = [
    ("kfjob_00538D80", "000006B0", "000007B0"),
    ("kfjob_00547200", "00000D18", "000014D8"),
]

here = os.path.dirname(os.path.abspath(__file__))
lifted = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "..", "work", "spu_jobs", "lifted")
for job, funcs in NATIVE.items():
    p = os.path.join(lifted, job, "spu_recomp.c")
    if not os.path.exists(p):
        print(f"{job}: not lifted here ({p})")
        continue
    s = open(p, encoding="latin-1").read()
    done = 0
    for f in funcs:
        name = f"{job}_spu_func_{f}"
        old = f"void {name}(spu_context* ctx) {{"
        new = f"void {name}_lifted(spu_context* ctx) {{"
        if new in s:
            continue
        if s.count(old) != 1:
            sys.exit(f"{job}: {name}'s definition found {s.count(old)} times")
        s = s.replace(old, new)
        done += 1
    for rj, fn, blk in REDIRECT:
        if rj != job:
            continue
        head = f"void {job}_spu_func_{fn}(spu_context* ctx) {{"
        a = s.index(head)
        b = s.index("\nvoid ", a + 1)
        label = f"\nloc_{blk}:\n"
        go = f"        {{ SPU_DIRECT(ctx, 0x{int(blk, 16):X}, {job}_spu_func_{blk}); }}   /* native_jobs.py */\n"
        body = s[a:b]
        if go in body:
            continue
        if body.count(label) != 1:
            sys.exit(f"{job}: label {blk} found {body.count(label)} times in {fn}")
        s = s[:a] + body.replace(label, label + go) + s[b:]
        done += 1
    if done:
        open(p, "w", encoding="latin-1", newline="\n").write(s)
    print(f"{job}: {len(funcs)} functions native ({done} renamed now)")
