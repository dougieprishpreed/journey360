"""Sample threads' instruction pointers in a running process and symbolize the hottest addresses, per thread.

usage: python tools/thread_sample.py <pid> <thread name | *> <seconds> [--hz N] [--top N] [--min-samples N]

Suspends the thread N times a second (default 500), reads RIP with GetThreadContext, resumes it, then groups the
samples by function through llvm-symbolizer (C:\\Program Files\\LLVM\\bin) against the process's main module and its
PDB. For the PC reference build (forever360_pc.exe, clang-cl): which lifted SPU function or runtime routine a thread
spends its time in. Read-only: the thread is only paused for the read.
"""
import argparse, collections, ctypes, ctypes.wintypes as W, os, subprocess, sys, time

k = ctypes.windll.kernel32
psapi = ctypes.windll.psapi
TH32CS_SNAPTHREAD = 0x4
THREAD_ALL = 0x0002 | 0x0008 | 0x0040 | 0x0800   # suspend/resume, get context, query, query limited
PROCESS_QUERY = 0x0400 | 0x0010


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", W.DWORD), ("cntUsage", W.DWORD), ("th32ThreadID", W.DWORD),
                ("th32OwnerProcessID", W.DWORD), ("tpBasePri", W.LONG), ("tpDeltaPri", W.LONG), ("dwFlags", W.DWORD)]


class CONTEXT(ctypes.Structure):       # x64 CONTEXT, only through Rip read here; 16-byte aligned buffer used below
    _fields_ = [("P1Home", ctypes.c_uint64), ("P2Home", ctypes.c_uint64), ("P3Home", ctypes.c_uint64),
                ("P4Home", ctypes.c_uint64), ("P5Home", ctypes.c_uint64), ("P6Home", ctypes.c_uint64),
                ("ContextFlags", W.DWORD), ("MxCsr", W.DWORD), ("SegCs", W.WORD), ("SegDs", W.WORD),
                ("SegEs", W.WORD), ("SegFs", W.WORD), ("SegGs", W.WORD), ("SegSs", W.WORD), ("EFlags", W.DWORD),
                ("Dr0", ctypes.c_uint64), ("Dr1", ctypes.c_uint64), ("Dr2", ctypes.c_uint64),
                ("Dr3", ctypes.c_uint64), ("Dr6", ctypes.c_uint64), ("Dr7", ctypes.c_uint64),
                ("Rax", ctypes.c_uint64), ("Rcx", ctypes.c_uint64), ("Rdx", ctypes.c_uint64),
                ("Rbx", ctypes.c_uint64), ("Rsp", ctypes.c_uint64), ("Rbp", ctypes.c_uint64),
                ("Rsi", ctypes.c_uint64), ("Rdi", ctypes.c_uint64), ("R8", ctypes.c_uint64),
                ("R9", ctypes.c_uint64), ("R10", ctypes.c_uint64), ("R11", ctypes.c_uint64),
                ("R12", ctypes.c_uint64), ("R13", ctypes.c_uint64), ("R14", ctypes.c_uint64),
                ("R15", ctypes.c_uint64), ("Rip", ctypes.c_uint64), ("rest", ctypes.c_byte * 1024)]


CONTEXT_CONTROL = 0x00100001
k.GetThreadDescription.argtypes = [W.HANDLE, ctypes.POINTER(ctypes.c_wchar_p)]
k.OpenThread.restype = W.HANDLE
k.OpenProcess.restype = W.HANDLE
k.CreateToolhelp32Snapshot.restype = W.HANDLE
k.SuspendThread.argtypes = [W.HANDLE]; k.SuspendThread.restype = W.DWORD
k.ResumeThread.argtypes = [W.HANDLE]
k.GetThreadContext.argtypes = [W.HANDLE, ctypes.c_void_p]
k.CloseHandle.argtypes = [W.HANDLE]
psapi.EnumProcessModules.argtypes = [W.HANDLE, ctypes.POINTER(ctypes.c_void_p), W.DWORD, ctypes.POINTER(W.DWORD)]
psapi.GetModuleFileNameExW.argtypes = [W.HANDLE, ctypes.c_void_p, W.LPWSTR, W.DWORD]


def threads_named(pid, name):
    """(tid, handle, label) of the threads named `name`, or every thread for '*' (label: name or tid)."""
    snap = k.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    te = THREADENTRY32(); te.dwSize = ctypes.sizeof(te)
    out = []
    ok = k.Thread32First(snap, ctypes.byref(te))
    while ok:
        if te.th32OwnerProcessID == pid:
            h = k.OpenThread(THREAD_ALL, False, te.th32ThreadID)
            if h:
                p = ctypes.c_wchar_p()
                nm = p.value if k.GetThreadDescription(h, ctypes.byref(p)) >= 0 and p.value else f"tid{te.th32ThreadID}"
                if name == "*" or nm == name:
                    out.append((te.th32ThreadID, h, nm))
                else:
                    k.CloseHandle(h)
        ok = k.Thread32Next(snap, ctypes.byref(te))
    k.CloseHandle(snap)
    return out


def main_module(pid):
    hp = k.OpenProcess(PROCESS_QUERY, False, pid)
    mods = (ctypes.c_void_p * 1)(); need = W.DWORD()
    psapi.EnumProcessModules(hp, mods, ctypes.sizeof(mods), ctypes.byref(need))
    path = ctypes.create_unicode_buffer(1024)
    psapi.GetModuleFileNameExW(hp, mods[0], path, 1024)
    return mods[0] or 0, path.value


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("pid", type=int); ap.add_argument("name"); ap.add_argument("seconds", type=float)
    ap.add_argument("--hz", type=int, default=500); ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--min-samples", type=int, default=50, help="skip threads with fewer samples in the exe")
    a = ap.parse_args()
    ts = threads_named(a.pid, a.name)
    if not ts:
        sys.exit(f"no thread named {a.name!r} in {a.pid}")
    base, exe = main_module(a.pid)
    buf = ctypes.create_string_buffer(ctypes.sizeof(CONTEXT) + 16)
    addr = (ctypes.addressof(buf) + 15) & ~15
    ctx = CONTEXT.from_address(addr)
    # Module size: an address past the image is another module's (ntdll's waits, the driver's).
    class MODINFO(ctypes.Structure):
        _fields_ = [("base", ctypes.c_void_p), ("size", W.DWORD), ("entry", ctypes.c_void_p)]
    mi = MODINFO()
    psapi.GetModuleInformation.argtypes = [W.HANDLE, ctypes.c_void_p, ctypes.POINTER(MODINFO), W.DWORD]
    psapi.GetModuleInformation(k.OpenProcess(PROCESS_QUERY, False, a.pid), ctypes.c_void_p(base), ctypes.byref(mi),
                               ctypes.sizeof(mi))
    size = mi.size or (1 << 40)
    samples = collections.defaultdict(collections.Counter)   # label -> rip -> count
    total = collections.Counter()
    end = time.time() + a.seconds
    while time.time() < end:
        for tid, h, label in ts:
            if k.SuspendThread(h) == 0xFFFFFFFF:
                continue
            ctx.ContextFlags = CONTEXT_CONTROL
            if k.GetThreadContext(h, ctypes.c_void_p(addr)):
                samples[label][ctx.Rip] += 1; total[label] += 1
            k.ResumeThread(h)
        time.sleep(1.0 / a.hz)
    for _, h, _ in ts:
        k.CloseHandle(h)
    keys = sorted({rip - base for c in samples.values() for rip in c if base <= rip < base + size})
    sym = r"C:\Program Files\LLVM\bin\llvm-symbolizer.exe"
    names = {}
    if os.path.exists(sym) and keys:
        q = "\n".join(f"0x{x:x}" for x in keys) + "\n"
        r = subprocess.run([sym, f"--obj={exe}", "--relative-address", "--functions=short", "--no-inlines"],
                           input=q, capture_output=True, text=True)
        blocks = [b for b in r.stdout.split("\n\n") if b.strip()]
        for x, b in zip(keys, blocks):
            names[x] = b.strip().splitlines()[0]
    # Other modules by range, named: ntdll (waits, locks), ucrtbase/vcruntime (memcpy), the Vulkan driver.
    hp = k.OpenProcess(PROCESS_QUERY, False, a.pid)
    mods = (ctypes.c_void_p * 1024)(); need = W.DWORD()
    psapi.EnumProcessModules(hp, mods, ctypes.sizeof(mods), ctypes.byref(need))
    ranges = []
    psapi.GetModuleBaseNameW.argtypes = [W.HANDLE, ctypes.c_void_p, W.LPWSTR, W.DWORD]
    for i in range(need.value // ctypes.sizeof(ctypes.c_void_p)):
        m = MODINFO()
        if mods[i] and psapi.GetModuleInformation(hp, ctypes.c_void_p(mods[i]), ctypes.byref(m), ctypes.sizeof(m)):
            nm = ctypes.create_unicode_buffer(260)
            psapi.GetModuleBaseNameW(hp, mods[i], nm, 260)
            ranges.append((m.base or 0, (m.base or 0) + m.size, nm.value))
    import struct as _st
    exports = {}
    def exports_of(name):
        """(rva, name) sorted, from the DLL's export table on disk: the nearest export below an address names it."""
        if name in exports:
            return exports[name]
        out = []
        try:
            d = open(os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", name), "rb").read()
            pe = _st.unpack_from("<I", d, 0x3C)[0]
            nsec = _st.unpack_from("<H", d, pe + 6)[0]; opt = pe + 24
            exp_rva = _st.unpack_from("<I", d, opt + 112)[0]
            secs = [_st.unpack_from("<8sIIII", d, opt + _st.unpack_from("<H", d, pe + 20)[0] + 40 * i) for i in range(nsec)]
            def off(rva):
                for _, vs, va, rs, ro in secs:
                    if va <= rva < va + max(vs, rs):
                        return rva - va + ro
                return None
            e = off(exp_rva)
            nnames, afunc, anames, aords = _st.unpack_from("<IIII", d, e + 24)[0:4] if False else (
                _st.unpack_from("<I", d, e + 24)[0], _st.unpack_from("<I", d, e + 28)[0],
                _st.unpack_from("<I", d, e + 32)[0], _st.unpack_from("<I", d, e + 36)[0])
            for i in range(nnames):
                nrva = _st.unpack_from("<I", d, off(anames) + 4 * i)[0]
                ordn = _st.unpack_from("<H", d, off(aords) + 2 * i)[0]
                frva = _st.unpack_from("<I", d, off(afunc) + 4 * ordn)[0]
                s = d[off(nrva):d.index(b"\0", off(nrva))].decode()
                out.append((frva, s))
        except Exception:
            pass
        exports[name] = sorted(out)
        return exports[name]
    def module_of(rip):
        for lo, hi, nm in ranges:
            if lo <= rip < hi:
                if nm.lower() in ("ntdll.dll", "kernelbase.dll", "kernel32.dll"):
                    ex = exports_of(nm)
                    rva = rip - lo
                    best = None
                    for frva, s in ex:
                        if frva <= rva: best = s
                        else: break
                    return f"{nm}!{best}" if best else nm
                return nm
        return "?"
    for label, c in sorted(samples.items(), key=lambda kv: -total[kv[0]]):
        byfn = collections.Counter()
        inside = 0
        for rip, n in c.items():
            if base <= rip < base + size:
                byfn[names.get(rip - base, f"?{rip - base:#x}")] += n; inside += n
            else:
                byfn[f"[{module_of(rip)}]"] += n
        if inside < a.min_samples:
            continue
        print(f"== {label}: {total[label]} samples, {inside} in the exe")
        for f, n in byfn.most_common(a.top):
            print(f"{100.0 * n / total[label]:6.1f}%  {f}")


if __name__ == "__main__":
    main()
