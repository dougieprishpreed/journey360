"""Finds everything the re-hosted game code needs patched (forever360's re-host, carried over), from the user's
decrypted EBOOT and Journey's two PRX modules.

usage: python -I tools/rehost_scan.py <EBOOT.elf> <loader dir> <prx dir> <out dir>
       loader dir: work/loader/EBOOT (ps3recomp's ppu_loader.py)
       prx dir:    work/prx (ps3recomp's lift_prx.py, one folder per module, relocated at the bases below)
       out dir:    work/rehost (game-derived, never committed)

The game's PowerPC code runs from a copy in an executable pool at guest + delta. What must change in it and in the
data it reads:
  stubs   each firmware import stub (32 bytes in .sceStub.text): a branch to the HLE thunk with the NID
  links   each EBOOT import of a PRX module's library: its slot gets the export's descriptor (the stub runs natively,
          as on the PS3 once sys_prx_load_module has linked the module)
  sc      each `sc` (lv2 syscall): a branch to a per-site trampoline that keeps LR
  opd     each function descriptor's code word (in the data window): + delta, so every indirect call lands in the pool
  jt      each switch dispatcher's table-base TOC slot: + delta, so the table read and the computed target both use
          the pool copy
The PRX modules are placed whole at fixed guest addresses (PRX_BASES) by the loader; their own firmware imports go
through descriptors made at load (their slots), their descriptors and jump tables as the EBOOT's.

Writes <out>/rehost.json (readable), <out>/rehost.bin (the EBOOT's patch list, J360RH01) and <out>/<module>.prxb (a
relocated module image and its patch list, J360PX02). Formats: console/rehost/rehost.c.
"""
import bisect, json, os, struct, sys

elf_path, loader_dir, prx_dir, out_dir = sys.argv[1:5]

# Where the console (and the test host) place the PRX modules: above the EBOOT's bss (0x00EDFE90), below xsdk's heap
# (0x01000000, console/platform/rehost_xsdk.c). tools/lift_prx.py must relocate them at these (tools/prepare.py).
PRX_BASES = {"elfUAGold": 0x00EE0000, "HotLoadUAGold": 0x00F50000}
NID_MODULE_START, NID_MODULE_STOP = 0xBC9A0086, 0xAB779874


def fields(ins):
    return (ins >> 26, (ins >> 21) & 31, (ins >> 16) & 31, (ins >> 11) & 31, (ins >> 1) & 1023)


def sx16(v):
    return v - 0x10000 if v & 0x8000 else v


def find_jump_tables(w, code_lo, code_hi, func_toc):
    """For each bctr, walk back for mtctr rX; add rX,rX,rB; lwzx rX,rI,rB; lwz rB,d(r2): the table's TOC slot."""
    jt = {}
    for a in range(code_lo, code_hi, 4):
        if w(a) != 0x4E800420:                      # bctr
            continue
        mt = None
        for b in range(a - 4, max(code_lo, a - 48), -4):
            ins = w(b)
            op, rs, ra, rb, xo = fields(ins)
            if mt is None:
                if op == 31 and xo == 467 and ((ins >> 11) & 0x3FF) == 0x120:   # mtctr rS
                    mt = rs
                continue
            if op == 31 and (xo & 511) == 266 and rs == mt:                    # add mt, ra, rb
                cands = (ra, rb)
                for c2 in range(b - 4, max(code_lo, b - 48), -4):
                    ins2 = w(c2)
                    op2, rt2, ra2, rb2, xo2 = fields(ins2)
                    if op2 == 31 and xo2 == 23 and rt2 in cands and rb2 in cands:  # lwzx rt, ra, rb
                        base = rb2 if rb2 in cands and rb2 != rt2 else ra2
                        for c3 in range(c2 - 4, max(code_lo, c2 - 64), -4):
                            ins3 = w(c3)
                            if ins3 >> 26 == 32 and (ins3 >> 21) & 31 == base:
                                disp = sx16(ins3 & 0xFFFF)
                                via = (ins3 >> 16) & 31
                                toc = func_toc(c3)
                                ptr = toc
                                if via != 2 and toc is not None:
                                    # journey360: the table base's slot is in a block the TOC points to, the block's
                                    # pointer loaded once near the function's start (lwz r30,d(r2) ... lwz rB,d'(r30))
                                    ptr = None
                                    for c4 in range(c3 - 4, max(code_lo, c3 - 4096), -4):
                                        ins4 = w(c4)
                                        if ins4 >> 26 == 32 and (ins4 >> 21) & 31 == via and (ins4 >> 16) & 31 == 2:
                                            ptr = w(toc + sx16(ins4 & 0xFFFF))
                                            break
                                if ptr is not None:
                                    slot = ptr + disp
                                    tbl = w(slot)
                                    if tbl is not None and code_lo <= tbl < code_hi:
                                        jt[slot] = (tbl, a)
                                break
                        break
                break
    return jt


def stub_slot(w, stub):
    """The slot an import stub loads its descriptor from: li/lis r12 + oris + lwz r12,d(r12)."""
    a, b, c = w(stub), w(stub + 4), w(stub + 8)
    if a is None or b is None or c is None:
        return None
    if (a & 0xFFFF0000) == 0x39800000 and (b & 0xFFFF0000) == 0x658C0000 and (c & 0xFFFF0000) == 0x818C0000:
        hi = (b & 0xFFFF) << 16 | (a & 0xFFFF)
        d = c & 0xFFFF
        d = d - 0x10000 if d & 0x8000 else d
        return (hi + d) & 0xFFFFFFFF
    return None


# ---- the EBOOT --------------------------------------------------------------------------------------------------
d = open(elf_path, "rb").read()
phoff = struct.unpack(">Q", d[0x20:0x28])[0]
phnum = struct.unpack(">H", d[0x38:0x3A])[0]
segs = []
for i in range(phnum):
    t, fl, off, va, pa, fs, ms, al = struct.unpack(">IIQQQQQQ", d[phoff + i * 56:phoff + i * 56 + 56])
    if t == 1 and ms:
        segs.append((va, off, fs, ms, fl))
code_va, code_off, code_fs = next((s[0], s[1], s[2]) for s in segs if s[4] & 1)


def w(a):
    for va, off, fs, ms, fl in segs:
        if va <= a < va + fs - 3:
            return struct.unpack(">I", d[off + a - va:off + a - va + 4])[0]
    return None


# .text and the stubs from the section headers: the import stubs are the last executable section (.sceStub.text),
# .text the largest.
shoff = struct.unpack(">Q", d[0x28:0x30])[0]
shnum = struct.unpack(">H", d[0x3C:0x3E])[0]
execs = []
for i in range(shnum):
    nm, ty, flags, addr, off, size = struct.unpack(">IIQQQQ", d[shoff + i * 64:shoff + i * 64 + 40])
    if ty == 1 and flags & 4 and size:
        execs.append((addr, addr + size))
execs.sort()
text = max(execs, key=lambda e: e[1] - e[0])
TEXT_END = text[1]
STUB_END = execs[-1][1]

funcs = json.load(open(os.path.join(loader_dir, "EBOOT.functions.json")))
imports = json.load(open(os.path.join(loader_dir, "EBOOT.imports.json")))

# PRX modules first: the EBOOT's imports of their libraries become links.
prx = {}
for name, base in PRX_BASES.items():
    mdir = os.path.join(prx_dir, name)
    ex = json.load(open(os.path.join(mdir, name + "_exports.json")))
    if int(ex["base"], 16) != base:
        sys.exit(f"{name} is relocated at {ex['base']}, the console wants 0x{base:08X}: re-run lift_prx.py --base")
    prx[name] = ex

stubs, links, unlinked = [], [], []
for x in imports:
    stub, nid, lib = int(x["stub"], 16), int(x["nid"], 16), x["library"]
    if lib in prx:
        opd = prx[lib]["exports"].get(lib, {}).get("0x%08X" % nid)
        slot = stub_slot(w, stub)
        if opd is None or slot is None:
            unlinked.append((lib, nid, stub))
            stubs.append((stub, nid, lib))      # an HLE call (unimplemented: logged) rather than a jump to nowhere
        else:
            links.append((slot, int(opd, 16)))
    else:
        stubs.append((stub, nid, lib))
stubs.sort()
links.sort()

sc = [a for a in range(code_va, TEXT_END, 4) if w(a) == 0x44000002]

tocs = {int(f["toc"], 16) for f in funcs if f.get("toc")}
starts = {int(f["start"], 16) for f in funcs}
opds = {int(f["opd"], 16) for f in funcs if f.get("opd")}
data_va, data_off, data_fs = next((s[0], s[1], s[2]) for s in segs if not s[4] & 1)
for o in range(0, data_fs - 8, 4):
    c, t = struct.unpack(">II", d[data_off + o:data_off + o + 8])
    if t in tocs and c in starts:
        opds.add(data_va + o)
opds = sorted(opds)

fstarts = sorted((int(f["start"], 16), int(f["end"], 16), int(f["toc"], 16) if f.get("toc") else None) for f in funcs)
fs_keys = [f[0] for f in fstarts]


def func_toc(a):
    i = bisect.bisect_right(fs_keys, a) - 1
    return fstarts[i][2] if i >= 0 and fstarts[i][0] <= a < fstarts[i][1] else None


jt = find_jump_tables(w, code_va, TEXT_END, func_toc)
jt_slots = sorted(jt)

os.makedirs(out_dir, exist_ok=True)
with open(os.path.join(out_dir, "rehost.bin"), "wb") as f:
    f.write(b"J360RH01")
    f.write(struct.pack(">II", code_va, code_fs))
    f.write(struct.pack(">I", len(stubs)))
    for a, n, _ in stubs:
        f.write(struct.pack(">II", a, n))
    for arr in (sc, opds, jt_slots):
        f.write(struct.pack(">I", len(arr)))
        f.write(struct.pack(">%dI" % len(arr), *arr))
    f.write(struct.pack(">I", len(links)))
    for s_, o_ in links:
        f.write(struct.pack(">II", s_, o_))
    f.write(struct.pack(">II", TEXT_END, STUB_END))
report = {"code_va": hex(code_va), "code_size": hex(code_fs), "text_end": hex(TEXT_END), "stub_end": hex(STUB_END),
          "stubs": len(stubs), "links": len(links), "unlinked": [[l, hex(n), hex(s)] for l, n, s in unlinked],
          "sc": len(sc), "opd": len(opds), "jt": len(jt_slots), "prx": {}}
print(f"EBOOT: text 0x{code_va:X}-0x{TEXT_END:X}, stubs to 0x{STUB_END:X}; {len(stubs)} firmware stubs, "
      f"{len(links)} PRX links ({len(unlinked)} unlinked), sc {len(sc)}, opd {len(opds)}, jump-table slots "
      f"{len(jt_slots)}")

# ---- the PRX modules --------------------------------------------------------------------------------------------
for name, base in PRX_BASES.items():
    mdir = os.path.join(prx_dir, name)
    ex = prx[name]
    img = open(os.path.join(mdir, name + "_image.bin"), "rb").read()
    imp = json.load(open(os.path.join(mdir, name + "_imports.json")))
    pd = open(os.path.join(os.path.dirname(prx_dir), "elf", name + ".prx"), "rb").read()
    # The code segment: the first LOAD segment (R+X), at base + its vaddr.
    pph = struct.unpack(">Q", pd[0x20:0x28])[0]
    pnum = struct.unpack(">H", pd[0x38:0x3A])[0]
    loads, floads = [], []
    for i in range(pnum):
        t, fl, off, va, pa, fs, ms, al = struct.unpack(">IIQQQQQQ", pd[pph + i * 56:pph + i * 56 + 56])
        if i == 0:
            modinfo = pa        # the first header's p_paddr: the module info's file offset
        if t == 1:
            loads.append((va, fs, ms, fl))
            floads.append((va, fs, off))

    def pfo(v):
        return next((off + v - va for va, fs, off in floads if va <= v < va + fs), None)

    # Variable imports (std::cout, _Ctype, ...): each names a list of references, (type, module address, addend),
    # that the firmware loader points at the library's object; lift_prx.py applies only the module's own
    # relocations, so these reach the console (rehost.c patches them, j360_hle.c holds the objects).
    p_vars = []
    imp_s, imp_e = struct.unpack(">II", pd[modinfo + 0x2C:modinfo + 0x34])
    o, oe = pfo(imp_s), pfo(imp_e)
    while o is not None and o < oe and pd[o]:
        sz = pd[o]
        nv = struct.unpack(">H", pd[o + 8:o + 10])[0]
        if nv and sz >= 36:
            vnids, vstubs = struct.unpack(">II", pd[o + 28:o + 36])
            for k in range(nv):
                vn = struct.unpack(">I", pd[pfo(vnids) + 4 * k:pfo(vnids) + 4 * k + 4])[0]
                r = pfo(struct.unpack(">I", pd[pfo(vstubs) + 4 * k:pfo(vstubs) + 4 * k + 4])[0])
                refs = []
                while True:
                    rt, ra, rd = struct.unpack(">III", pd[r:r + 12])
                    if rt == 0:
                        break
                    refs.append((rt, base + ra, rd))
                    r += 12
                p_vars.append((vn, refs))
        o += sz
    cseg = next(l for l in loads if l[3] & 1)
    p_code_va, p_code_size = base + cseg[0], cseg[1]
    toc = int(ex["toc"], 16)

    def pw(a, img=img, base=base):
        o = a - base
        return struct.unpack(">I", img[o:o + 4])[0] if 0 <= o <= len(img) - 4 else None

    p_imports = sorted((int(slot, 16), int(nid, 16)) for lib, tbl in imp.items() for nid, slot in tbl.items())
    p_sc = [a for a in range(p_code_va, p_code_va + p_code_size, 4) if pw(a) == 0x44000002]
    # Descriptors: (code, toc) pairs anywhere in the image whose toc is the module's and whose code is in its code.
    p_opd = []
    for o in range(0, len(img) - 8, 4):
        c, t = struct.unpack(">II", img[o:o + 8])
        if t == toc and p_code_va <= c < p_code_va + p_code_size:
            p_opd.append(base + o)
    p_jt = sorted(find_jump_tables(pw, p_code_va, p_code_va + p_code_size, lambda a, toc=toc: toc))
    syslib = ex["exports"].get("!syslib", {})
    start_opd = int(syslib.get("0x%08X" % NID_MODULE_START, "0"), 16)
    stop_opd = int(syslib.get("0x%08X" % NID_MODULE_STOP, "0"), 16)
    with open(os.path.join(out_dir, name + ".prxb"), "wb") as f:
        f.write(b"J360PX02")
        f.write(struct.pack(">IIIIIII", base, len(img), p_code_va, p_code_size, toc, start_opd, stop_opd))
        f.write(struct.pack(">I", len(p_imports)))
        for s_, n_ in p_imports:
            f.write(struct.pack(">II", s_, n_))
        for arr in (p_sc, p_opd, p_jt):
            f.write(struct.pack(">I", len(arr)))
            f.write(struct.pack(">%dI" % len(arr), *arr))
        f.write(struct.pack(">I", len(p_vars)))
        for vn, refs in p_vars:
            f.write(struct.pack(">II", vn, len(refs)))
            for r in refs:
                f.write(struct.pack(">III", *r))
        f.write(img)
    report["prx"][name] = {"base": hex(base), "size": hex(len(img)), "code": [hex(p_code_va), hex(p_code_size)],
                           "toc": hex(toc), "module_start": hex(start_opd), "module_stop": hex(stop_opd),
                           "imports": len(p_imports), "sc": len(p_sc), "opd": len(p_opd), "jt": len(p_jt),
                           "vars": {"0x%08X" % vn: len(refs) for vn, refs in p_vars}}
    print(f"{name}: 0x{base:08X} +0x{len(img):X}, code 0x{p_code_va:08X} +0x{p_code_size:X}, toc 0x{toc:08X}, "
          f"start 0x{start_opd:08X}; {len(p_imports)} imports, {len(p_vars)} variables "
          f"({sum(len(r) for _, r in p_vars)} references), sc {len(p_sc)}, opd {len(p_opd)}, jt {len(p_jt)}")
json.dump(report, open(os.path.join(out_dir, "rehost.json"), "w"), indent=1)
