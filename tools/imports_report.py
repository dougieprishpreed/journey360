"""Resolve the EBOOT's firmware imports and check each against ps3recomp's HLE sources.

usage: python tools/imports_report.py <imports.json> <ps3recomp dir> <out.md>

A function counts as implemented when ps3recomp's libs/ or runtime/ define a C
function of that name; the body is then searched for stub markers so the report
can flag "returns CELL_OK only" bodies.
"""
import json, os, re, sys
from collections import defaultdict

imports_path, repo, out_path = sys.argv[1:4]
sys.path.insert(0, os.path.join(repo, "tools"))
from nid_database import NIDDatabase  # noqa: E402

db = NIDDatabase()
db.load_builtins()
db.load_implemented(repo)
protos = os.path.join(repo, "tools", "nid_from_protos.json")
if os.path.exists(protos):
    try:
        db.load_json(protos)
    except Exception:
        pass

# Gather C sources once.
src = {}
for root in ("libs", "runtime"):
    for dp, _, fns in os.walk(os.path.join(repo, root)):
        if "tests" in dp.replace("\\", "/").split("/"):
            continue
        for fn in fns:
            if fn.endswith((".c", ".cpp", ".cc")):
                p = os.path.join(dp, fn)
                src[p] = open(p, encoding="utf-8", errors="replace").read()

STUB_HINTS = re.compile(r"\b(stub|STUB|not implemented|NOT_SUPPORTED|TODO|no actual|unimplemented)\b")


def find_def(name):
    pat = re.compile(r"^[A-Za-z_][\w \t\*]*\b" + re.escape(name) + r"\s*\([^;{]*\)\s*\{", re.M)
    for p, text in src.items():
        m = pat.search(text)
        if not m:
            continue
        # crude body extraction
        i, depth = m.end() - 1, 0
        for j in range(i, min(len(text), i + 20000)):
            c = text[j]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    body = text[i:j + 1]
                    lines = body.count("\n")
                    return os.path.relpath(p, repo), lines, bool(STUB_HINTS.search(body))
        return os.path.relpath(p, repo), -1, False
    return None


imports = json.load(open(imports_path))
by_lib = defaultdict(list)
for e in imports:
    nid = int(e["nid"], 16)
    r = db.lookup_nid(nid)
    name = r[1] if r else None
    hit = find_def(name) if name else None
    by_lib[e["library"]].append((e["nid"], name, hit))

lines = ["# Firmware imports of EBOOT.elf vs ps3recomp HLE", ""]
lines.append("| Library | Imports | Named | Defined in ps3recomp | Short (<=6 lines) or stub-marked |")
lines.append("|---|---|---|---|---|")
tot = [0, 0, 0, 0]
for lib in sorted(by_lib, key=lambda l: -len(by_lib[l])):
    ent = by_lib[lib]
    named = sum(1 for _, n, _ in ent if n)
    defined = sum(1 for _, _, h in ent if h)
    weak = sum(1 for _, _, h in ent if h and (h[2] or 0 <= h[1] <= 6))
    tot = [a + b for a, b in zip(tot, (len(ent), named, defined, weak))]
    lines.append(f"| {lib} | {len(ent)} | {named} | {defined} | {weak} |")
lines.append(f"| **total** | {tot[0]} | {tot[1]} | {tot[2]} | {tot[3]} |")
lines.append("")
for lib in sorted(by_lib):
    lines.append(f"## {lib}")
    lines.append("")
    for nid, name, hit in sorted(by_lib[lib], key=lambda x: x[1] or "~"):
        if not name:
            lines.append(f"- `{nid}` unresolved")
        elif not hit:
            lines.append(f"- `{name}` **missing**")
        else:
            flag = " (stub-marked)" if hit[2] else ""
            lines.append(f"- `{name}` {hit[0]}, {hit[1]} lines{flag}")
    lines.append("")
open(out_path, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
print("\n".join(lines[:4 + len(by_lib) + 2]))
