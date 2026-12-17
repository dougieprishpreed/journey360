"""360convert: prepares your own copy of Journey (the PS3 PlayStation Network release) for journey360 on the Xbox 360.

360convert.cmd runs it in its own folder, which holds (or will hold) the journey360 folder. It asks for the game's
.pkg (a file open dialog; or drop the .pkg on 360convert.cmd) and finds its license (.rap) beside it, asking for it if
it isn't there. Then it
  1. unpacks the .pkg (retail PS3 packages: AES-128-CTR),
  2. fits the textures to the 360's memory: the large ones lose their top mip level (pssg_fit.py),
  3. derives the license key from the .rap and decrypts EBOOT.BIN and the two .sprx modules to ELF (NPDRM SELF),
  4. scans the decrypted code for what the re-host patches (ps3recomp's ppu_loader.py and lift_prx.py, then
     rehost_scan.py): rehost.bin and a .prxb for each module,
  5. writes it all into journey360\\: EBOOT.elf, rehost.bin, elfUAGold.prxb, HotLoadUAGold.prxb and disc\\PS3_GAME\\
     (the game's files; Guard.txt.edat gets its license key beside it, Guard.txt.edat.rifkey).
default.xex comes from your own build (docs/BUILDING.md); 360convert does not touch it.

    360convert.cmd [path to the .pkg] [--rap <file>] [--out <folder>] [--keep-work] [--no-pause]

Made for Journey (USA), NPUA80275 (UP9000-NPUA80275_00-JOURNEYYYPRIVATE). From a source checkout:
    python tools/convert360/360convert.py [<pkg>] [--rap <rap>] [--out <folder>]
"""
import argparse
import ctypes
import glob
import os
import shutil
import subprocess
import sys
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import ps3crypto  # noqa: E402
import pssg_fit  # noqa: E402

# the helper scripts: beside this one in the 360convert folder (app/), in tools/ and deps/ps3recomp/tools in a checkout
def helper(name):
    for d in (HERE, os.path.join(HERE, ".."), os.path.join(HERE, "..", "..", "deps", "ps3recomp", "tools")):
        p = os.path.abspath(os.path.join(d, name))
        if os.path.isfile(p):
            return p
    raise FileNotFoundError(name)


CONTENT_ID = "UP9000-NPUA80275_00-JOURNEYYYPRIVATE"
MODULES = {"elfUAGold": 0x00EE0000, "HotLoadUAGold": 0x00F50000}   # tools/rehost_scan.py PRX_BASES
FATX_NAME = 42


def fatx_name(part):
    """A name the 360's FATX takes (at most 42 characters): longer ones become their first 33 characters, '_' and the
    FNV-1a 32 of the whole name in hex (ps3recomp's ppu_fs.cpp, fatx_short_names, finds them the same way)."""
    if len(part) <= FATX_NAME:
        return part
    h = 2166136261
    for b in part.encode("utf-8"):
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return part[:33] + "_%08x" % h


def choose_file(title, filt):
    """A path from the Windows file open dialog, or None."""
    class OPENFILENAMEW(ctypes.Structure):
        _fields_ = [("lStructSize", ctypes.c_uint32), ("hwndOwner", ctypes.c_void_p), ("hInstance", ctypes.c_void_p),
                    ("lpstrFilter", ctypes.c_wchar_p), ("lpstrCustomFilter", ctypes.c_wchar_p),
                    ("nMaxCustFilter", ctypes.c_uint32), ("nFilterIndex", ctypes.c_uint32),
                    ("lpstrFile", ctypes.c_wchar_p), ("nMaxFile", ctypes.c_uint32),
                    ("lpstrFileTitle", ctypes.c_wchar_p), ("nMaxFileTitle", ctypes.c_uint32),
                    ("lpstrInitialDir", ctypes.c_wchar_p), ("lpstrTitle", ctypes.c_wchar_p),
                    ("Flags", ctypes.c_uint32), ("nFileOffset", ctypes.c_uint16), ("nFileExtension", ctypes.c_uint16),
                    ("lpstrDefExt", ctypes.c_wchar_p), ("lCustData", ctypes.c_void_p), ("lpfnHook", ctypes.c_void_p),
                    ("lpTemplateName", ctypes.c_wchar_p), ("pvReserved", ctypes.c_void_p),
                    ("dwReserved", ctypes.c_uint32), ("FlagsEx", ctypes.c_uint32)]
    if os.name != "nt":
        return None
    buf = ctypes.create_unicode_buffer(1024)
    ofn = OPENFILENAMEW()
    ofn.lStructSize = ctypes.sizeof(OPENFILENAMEW)
    ofn.lpstrFilter = filt
    ofn.nFilterIndex = 1
    ofn.lpstrFile = ctypes.cast(buf, ctypes.c_wchar_p)
    ofn.nMaxFile = len(buf)
    ofn.lpstrTitle = title
    ofn.Flags = 0x00001000 | 0x00000800 | 0x00080000 | 0x00000008   # file and path must exist, explorer, keep cwd
    if not ctypes.windll.comdlg32.GetOpenFileNameW(ctypes.byref(ofn)):
        return None
    return buf.value


def find_rap(pkg_path, content_id):
    folder = os.path.dirname(os.path.abspath(pkg_path))
    for cand in (os.path.join(folder, content_id + ".rap"), *glob.glob(os.path.join(folder, "*.rap")),
                 *glob.glob(os.path.join(folder, "**", "*.rap"), recursive=True)):
        if os.path.isfile(cand) and os.path.getsize(cand) == 16:
            return cand
    return None


def step(title):
    print(title, flush=True)
    return time.time()


def run(log, args):
    log.write("\n==== " + " ".join(args) + "\n")
    log.flush()
    # the helper's own folder on the path (its imports: ppu_loader.py takes elf_parser.py from beside it)
    env = dict(os.environ, PYTHONPATH=os.path.dirname(args[0]), PYTHONNOUSERSITE="1")
    r = subprocess.run([sys.executable] + args, stdout=log, stderr=subprocess.STDOUT, env=env)
    if r.returncode:
        raise RuntimeError("%s failed (exit %d): see 360convert.log" % (os.path.basename(args[0]), r.returncode))


def main():
    ap = argparse.ArgumentParser(description="Prepare your own Journey (PS3, NPUA80275) for journey360.")
    ap.add_argument("pkg", nargs="?", help="the game's .pkg (dropped on 360convert.cmd)")
    ap.add_argument("--rap", help="the license (.rap); looked for beside the .pkg when left out")
    ap.add_argument("--out", default=os.path.join(os.getcwd(), "journey360"), help="the journey360 folder")
    ap.add_argument("--keep-work", action="store_true", help="keep the intermediate files")
    ap.add_argument("--no-pause", action="store_true", help="no \"Press Enter to close\" at the end")
    a = ap.parse_args()

    print("360convert: journey360's data from your own Journey (PS3)\n", flush=True)
    pkg_path = a.pkg or choose_file("360convert: choose Journey's .pkg",
                                    "PS3 package (*.pkg)\0*.pkg\0All files\0*.*\0\0")
    if not pkg_path:
        print("No .pkg chosen: nothing done.")
        return 1
    pkg = ps3crypto.Pkg(pkg_path)
    if pkg.content_id != CONTENT_ID:
        print("This package is %s; 360convert is made for Journey (USA), %s." % (pkg.content_id, CONTENT_ID))
        return 1
    rap_path = a.rap or find_rap(pkg_path, pkg.content_id) or choose_file(
        "360convert: choose the license for %s (%s.rap)" % (pkg.content_id, pkg.content_id),
        "License (*.rap)\0*.rap\0All files\0*.*\0\0")
    if not rap_path:
        print("No license (.rap) found or chosen: nothing done.")
        return 1
    rif = ps3crypto.rap_to_rif(open(rap_path, "rb").read()[:16])

    out = os.path.abspath(a.out)
    base = os.path.dirname(out)
    work = os.path.join(base, "360convert_work")
    os.makedirs(work, exist_ok=True)
    free = shutil.disk_usage(base).free
    if free < (2 << 30):
        print("%s has %.1f GB free; 360convert needs about 2 GB while it works." % (base, free / 2**30))
        return 1
    print("Package: %s\nLicense: %s\nOutput:  %s\n" % (pkg_path, rap_path, out), flush=True)
    log = open(os.path.join(base, "360convert.log"), "w", encoding="utf-8")

    t0 = step("1/5 Unpacking the package")
    game = os.path.join(out, "disc", "PS3_GAME")
    items = list(pkg.items())
    total = sum(s for _, _, s, d in items if not d)
    done = 0
    long_names = []
    for name, off, size, is_dir in items:
        rel = name.replace("\\", "/")
        if any(len(part) > FATX_NAME for part in rel.split("/")):
            long_names.append(rel)
        dst = os.path.join(game, *[fatx_name(part) for part in rel.split("/")])
        if is_dir:
            os.makedirs(dst, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if rel.upper() == "USRDIR/EBOOT.BIN" or rel.lower().endswith(".sprx"):
            dst = os.path.join(work, os.path.basename(rel))   # decrypted below; the console needs only the ELFs
        if not (os.path.isfile(dst) and os.path.getsize(dst) == size):
            pkg.extract(off, size, dst)
        done += size
        log.write("%s %d\n" % (rel, size))
    print("    %d files, %.0f MB, in %d s" % (len(items), total / 2**20, time.time() - t0), flush=True)
    if long_names:
        log.write("names past FATX's 42 characters, stored shortened: %s\n" % long_names)
        print("    %d names longer than the 360's file system takes stored shortened" % len(long_names))

    t0 = step("2/5 Fitting the textures to the 360's memory")
    files, textures, saved = pssg_fit.fit_tree(os.path.join(game, "USRDIR", "Data"), log)
    print("    %d textures in %d files, %.0f MB smaller, in %d s" % (textures, files, saved / 2**20, time.time() - t0),
          flush=True)

    t0 = step("3/5 Decrypting the game's code")
    elf_dir = os.path.join(work, "elf")
    os.makedirs(elf_dir, exist_ok=True)
    selfs = [("EBOOT.BIN", "EBOOT.elf")] + [(m + ".sprx", m + ".prx") for m in MODULES]
    for src, dst in selfs:
        data = ps3crypto.decrypt_self(open(os.path.join(work, src), "rb").read(), rif)
        open(os.path.join(elf_dir, dst), "wb").write(data)
        log.write("%s -> %s, %d bytes\n" % (src, dst, len(data)))
    edat = os.path.join(game, "USRDIR", "Data", "Guard", "Guard.txt.edat")
    if os.path.isfile(edat):
        open(edat + ".rifkey", "wb").write(rif)
    print("    done in %d s" % (time.time() - t0), flush=True)

    t0 = step("4/5 Finding what the re-host patches")
    loader = os.path.join(work, "loader", "EBOOT")
    run(log, [helper("ppu_loader.py"), os.path.join(elf_dir, "EBOOT.elf"), "-o", loader])
    prx = os.path.join(work, "prx")
    for m, b in MODULES.items():
        run(log, [helper("lift_prx.py"), os.path.join(elf_dir, m + ".prx"), "--base", "0x%08X" % b,
                  "--output", os.path.join(prx, m)])
    rehost = os.path.join(work, "rehost")
    os.makedirs(rehost, exist_ok=True)
    run(log, [helper("rehost_scan.py"), os.path.join(elf_dir, "EBOOT.elf"), loader, prx, rehost])
    print("    done in %d s" % (time.time() - t0), flush=True)

    t0 = step("5/5 Writing journey360")
    shutil.copyfile(os.path.join(elf_dir, "EBOOT.elf"), os.path.join(out, "EBOOT.elf"))
    for f in ["rehost.bin"] + [m + ".prxb" for m in MODULES]:
        shutil.copyfile(os.path.join(rehost, f), os.path.join(out, f))
    print("    done in %d s" % (time.time() - t0), flush=True)
    log.close()
    if not a.keep_work:
        shutil.rmtree(work, ignore_errors=True)
    print("\nDone. Put your own default.xex (docs/BUILDING.md) in %s and copy the folder to your console." % out)
    return 0


if __name__ == "__main__":
    try:
        rc = main()
    except Exception:
        traceback.print_exc()
        rc = 1
    if "--no-pause" not in sys.argv:
        try:
            input("\nPress Enter to close.")
        except EOFError:
            pass
    sys.exit(rc)
