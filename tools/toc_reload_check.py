"""Finds lifted call sites that reload r2 from 0x28(r1) after calling a function that never saves it there.

usage: python -I tools/toc_reload_check.py <lift dir>

The PPC64 ELFv1 caller reloads its TOC (`ld r2,0x28(r1)`) after a call that went through a stub: an import stub
(lifted as ps3_hle_call, whose runtime side stores r2 there) or a linker TOC-switch stub (`std r2,0x28(r1)`,
`addis/addi r2`, `b target`). A reload after a call to anything else reads whatever the slot held: a stale TOC.
"""
import collections, os, re, sys

lift = sys.argv[1]
func_re = re.compile(r"^void (func_[0-9A-F]{8})\(ppu_context\* ctx\) \{")
call_re = re.compile(r"ctx->lr = 0x([0-9A-F]{8}); (func_[0-9A-F]{8})\(ctx\); DRAIN_TRAMPOLINE\(ctx\);")
reload = "ctx->gpr[2] = vm_read64(ctx->gpr[1] + 0x28);"
saves = set()   # functions whose first statements store r2 to 0x28(r1) or call the HLE
first_lines = {}
sites = []      # (caller, return address, callee)
for fn in sorted(os.listdir(lift)):
    if not (fn.startswith("ppu_recomp_") and fn.endswith(".cpp")):
        continue
    cur, body_n, prev_call = None, 0, None
    for line in open(os.path.join(lift, fn), encoding="latin-1"):
        s = line.strip()
        m = func_re.match(s)
        if m:
            cur, body_n, prev_call = m.group(1), 0, None
            continue
        if cur is None:
            continue
        if body_n < 3 and s and s != "PPU_MM_SNAP":
            body_n += 1
            if s.startswith("vm_write64(ctx->gpr[1] + 0x28, ctx->gpr[2]);") or "ps3_hle_call(" in s:
                saves.add(cur)
        c = call_re.search(s)
        if c:
            prev_call = (c.group(1), c.group(2))
            continue
        if s == reload and prev_call:
            sites.append((cur, prev_call[0], prev_call[1]))
        if s and not s.startswith("/*"):
            prev_call = None
bad = [x for x in sites if x[2] not in saves]
print(f"{len(sites)} reloads after direct calls; {len(saves)} saving callees; {len(bad)} reloads after a non-saving callee")
by_callee = collections.Counter(x[2] for x in bad)
for callee, n in by_callee.most_common(25):
    ex = next(x for x in bad if x[2] == callee)
    print(f"  {callee}: {n} sites, e.g. in {ex[0]} returning to 0x{ex[1]}")
