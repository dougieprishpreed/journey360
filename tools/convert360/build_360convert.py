"""build_360convert: the 360convert folder players run, the official signed Python beside the converter's sources.

    work/convert360/release/360convert/
      360convert.cmd    what players run: double-click it (a dialog asks for Journey's .pkg), or drop the .pkg on it;
                        the journey360 folder is made beside it
      python/           the Python that runs this script, laid out as python.org's embeddable package (python.exe, its
                        DLLs, the standard library compiled into python3XY.zip, python3XY._pth; no Tcl/Tk)
      packages/         pycryptodome as pip installed it from PyPI (the PS3 package and SELF decryption)
      app/              360convert.py, ps3crypto.py, pssg_fit.py, rehost_scan.py and ps3recomp's ppu_loader.py, elf_parser.py and
                        lift_prx.py
    work/convert360/release/360convert.zip   that folder, zipped

No program of ours is in the folder (antivirus engines flag new unsigned programs such as PyInstaller's): python.exe
and its DLLs carry the Python Software Foundation's signature, the packages are PyPI's own files.

    py -3.13 tools\\convert360\\build_360convert.py

The Python running it needs pycryptodome (py -3.13 -m pip install pycryptodome).
"""
import argparse
import importlib.metadata
import os
import py_compile
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
ROOT = os.path.dirname(TOOLS)
OUT = os.path.join(ROOT, 'work', 'convert360', 'release', '360convert')
TAG = 'python%d%d' % sys.version_info[:2]
PS3RECOMP_TOOLS = os.path.join(ROOT, 'deps', 'ps3recomp', 'tools')

APP = [os.path.join(HERE, '360convert.py'), os.path.join(HERE, 'ps3crypto.py'), os.path.join(HERE, 'pssg_fit.py'),
       os.path.join(TOOLS, 'rehost_scan.py')] + \
      [os.path.join(PS3RECOMP_TOOLS, m) for m in ('ppu_loader.py', 'elf_parser.py', 'lift_prx.py')]
PACKAGES = ['pycryptodome']

CORE = ['python.exe', TAG + '.dll', 'python3.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'LICENSE.txt']
NOT_EMBEDDED = {'_tkinter.pyd', 'tcl86t.dll', 'tk86t.dll', 'zlib1.dll'}
SKIP_DIRS = {'site-packages', 'test', 'tests', 'idle_test', 'idlelib', 'tkinter', 'turtledemo', 'ensurepip', 'venv',
             '__pycache__', 'pydoc_data', '__phello__'}
SKIP_EXT = ('.h', '.hpp', '.c', '.cpp', '.pxd', '.pyx', '.pyi', '.lib', '.a', '.pyc')


def stdlib_zip(lib, dst):
    """The standard library's modules compiled (sourceless .pyc, as in the embeddable package) into dst."""
    count = 0
    tmp = tempfile.mkdtemp()
    try:
        with zipfile.ZipFile(dst, 'w', zipfile.ZIP_DEFLATED) as z:
            for dirpath, dirnames, filenames in os.walk(lib):
                dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
                for name in sorted(filenames):
                    if not name.endswith('.py'):
                        continue
                    src = os.path.join(dirpath, name)
                    rel = os.path.relpath(src, lib).replace(os.sep, '/')
                    pyc = os.path.join(tmp, 'm.pyc')
                    try:
                        py_compile.compile(src, cfile=pyc, dfile=rel, doraise=True,
                                           invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)
                    except py_compile.PyCompileError:
                        continue                    # a file meant not to compile (none outside the tests)
                    z.write(pyc, rel[:-3] + '.pyc')
                    count += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return count


def norm(name):
    return re.sub(r'[-_.]+', '-', name).lower()


def requirements(dist):
    """dist's requirements that hold here: no extra, and a marker (if any) true for this Python."""
    out = []
    for req in dist.requires or []:
        name = re.match(r'\s*([A-Za-z0-9][A-Za-z0-9._-]*)', req).group(1)
        marker = req.split(';', 1)[1] if ';' in req else ''
        if 'extra' in marker:
            continue
        if marker:
            try:
                from packaging.markers import Marker
                if not Marker(marker).evaluate():
                    continue
            except ImportError:
                if 'python_version <' in marker:   # without packaging: the old-Python backports are the only kind
                    continue
        out.append(name)
    return out


def closure(names):
    """The distributions names need, each once, in a stable order."""
    seen, order, todo = set(), [], list(names)
    while todo:
        n = todo.pop(0)
        if norm(n) in seen:
            continue
        seen.add(norm(n))
        d = importlib.metadata.distribution(n)
        order.append(d)
        todo += requirements(d)
    return order


def copy_dist(dist, site, dst):
    """dist's installed files (its RECORD) under site into dst: modules, extension modules, its DLLs, its metadata.
    Not the launchers pip made in Scripts (f2py.exe and the like: programs, and none is run) nor what SKIP_EXT names."""
    n = size = 0
    for f in dist.files or []:
        src = os.path.normpath(os.path.join(site, str(f)))
        if not src.lower().startswith(site.lower() + os.sep) or not os.path.isfile(src):
            continue                                # Scripts\*.exe and the like (outside site-packages)
        rel = os.path.relpath(src, site)
        parts = rel.lower().split(os.sep)
        if any(p in ('__pycache__', 'tests', 'testing') for p in parts[:-1]) or rel.lower().endswith(SKIP_EXT):
            continue
        out = os.path.join(dst, rel)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        shutil.copy2(src, out)
        n += 1
        size += os.path.getsize(src)
    return n, size


def main():
    argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter).parse_args()
    base = sys.base_prefix
    if os.name != 'nt' or sys.maxsize <= 2 ** 32:
        raise SystemExit('build_360convert: a 64-bit Windows Python from python.org runs this')
    release = os.path.dirname(OUT)
    if os.path.isdir(release):
        shutil.rmtree(release)
    py = os.path.join(OUT, 'python')
    app = os.path.join(OUT, 'app')
    pkgs = os.path.join(OUT, 'packages')
    for d in (py, app, pkgs):
        os.makedirs(d)
    for name in CORE:
        shutil.copy2(os.path.join(base, name), py)
    for name in sorted(os.listdir(os.path.join(base, 'DLLs'))):
        if (name.endswith('.pyd') or name.endswith('.dll')) and name not in NOT_EMBEDDED:
            shutil.copy2(os.path.join(base, 'DLLs', name), py)
    modules = stdlib_zip(os.path.join(base, 'Lib'), os.path.join(py, TAG + '.zip'))
    with open(os.path.join(py, TAG + '._pth'), 'w', newline='\r\n') as f:
        f.write('%s.zip\n.\n..\\app\n..\\packages\n' % TAG)
    for src in APP:
        shutil.copy2(src, app)
    site = os.path.join(base, 'Lib', 'site-packages')
    for d in closure(PACKAGES):
        n, size = copy_dist(d, site, pkgs)
        print('  %-20s %-10s %4d files, %5.1f MB' % (d.metadata['Name'], d.version, n, size / 1048576.0))

    with open(os.path.join(OUT, '360convert.cmd'), 'w', newline='\r\n') as f:
        f.write('@echo off\n'
                'rem 360convert: prepares your own Journey (PS3, NPUA80275) for the journey360 Xbox 360 port. It runs\n'
                'rem app\\360convert.py on the official Python in python\\ (signed by the Python Software Foundation),\n'
                'rem and makes the journey360 folder beside this file. Double-click it, or drop the .pkg on it.\n'
                'cd /d "%~dp0"\n'
                '"%~dp0python\\python.exe" "%~dp0app\\360convert.py" %*\n')

    probe = ('import sys, os;'
             'assert all(p.lower().startswith(sys.argv[1].lower()) for p in sys.path), sys.path;'
             'import ctypes, zlib, struct, subprocess, json, bisect, Crypto.Cipher.AES;'
             'import ps3crypto, elf_parser, ppu_loader, lift_prx;'
             'assert Crypto.__file__.lower().startswith(sys.argv[1].lower());'
             'print("probe ok", sys.version.split()[0], "pycryptodome", Crypto.__version__)')
    env = dict(os.environ, PYTHONPATH='', PYTHONHOME='')
    r = subprocess.run([os.path.join(py, 'python.exe'), '-c', probe, OUT], cwd=OUT, env=env,
                       capture_output=True, text=True)
    if r.returncode:
        raise SystemExit('build_360convert: the folder\'s Python failed its probe:\n%s%s' % (r.stdout, r.stderr))
    size = sum(os.path.getsize(os.path.join(d, n)) for d, _, ns in os.walk(OUT) for n in ns)
    print('%s (%d standard library modules, %.1f MB in all)' % (r.stdout.strip(), modules, size / 1048576.0))

    zpath = os.path.join(release, '360convert.zip')
    with zipfile.ZipFile(zpath, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for d, dirnames, names in os.walk(OUT):
            dirnames.sort()
            for n in sorted(names):
                full = os.path.join(d, n)
                z.write(full, os.path.relpath(full, release))
    print('built %s (ship that folder whole; players run 360convert.cmd)' % OUT)
    print('zipped %s (%.1f MB)' % (zpath, os.path.getsize(zpath) / 1048576.0))


if __name__ == '__main__':
    main()
