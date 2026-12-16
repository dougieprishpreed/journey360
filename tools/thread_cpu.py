"""Sample per-thread CPU time of a running process, grouped by thread description.

usage: python tools/thread_cpu.py <pid> <warmup_s> <window_s> [--every N] [--out file]

Waits warmup_s, then measures every thread's kernel+user time over window_s
(optionally printing every N seconds) and prints CPU ms per second per thread
name. RPCS3 names its threads ("PPU[...] main_thread", "SPU[...] ...",
"rsx::thread", ...), so the table shows emulated PPU/SPU load directly.
"""
import ctypes, ctypes.wintypes as W, sys, time, argparse, collections

k = ctypes.windll.kernel32
TH32CS_SNAPTHREAD = 0x4
THREAD_QUERY_LIMITED_INFORMATION = 0x0800


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", W.DWORD), ("cntUsage", W.DWORD), ("th32ThreadID", W.DWORD),
                ("th32OwnerProcessID", W.DWORD), ("tpBasePri", W.LONG), ("tpDeltaPri", W.LONG),
                ("dwFlags", W.DWORD)]


GetThreadDescription = k.GetThreadDescription
GetThreadDescription.argtypes = [W.HANDLE, ctypes.POINTER(ctypes.c_wchar_p)]


def threads_of(pid):
    snap = k.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    te = THREADENTRY32()
    te.dwSize = ctypes.sizeof(te)
    out = []
    ok = k.Thread32First(snap, ctypes.byref(te))
    while ok:
        if te.th32OwnerProcessID == pid:
            out.append(te.th32ThreadID)
        ok = k.Thread32Next(snap, ctypes.byref(te))
    k.CloseHandle(snap)
    return out


def sample(pid):
    res = {}
    for tid in threads_of(pid):
        h = k.OpenThread(THREAD_QUERY_LIMITED_INFORMATION, False, tid)
        if not h:
            continue
        c, e, kt, ut = (W.FILETIME() for _ in range(4))
        name = ctypes.c_wchar_p()
        desc = ""
        if GetThreadDescription(h, ctypes.byref(name)) >= 0 and name.value:
            desc = name.value
            k.LocalFree(name)
        if k.GetThreadTimes(h, ctypes.byref(c), ctypes.byref(e), ctypes.byref(kt), ctypes.byref(ut)):
            t = ((kt.dwHighDateTime << 32) | kt.dwLowDateTime) + ((ut.dwHighDateTime << 32) | ut.dwLowDateTime)
            res[tid] = (desc or f"tid{tid}", t / 1e4)  # ms
        k.CloseHandle(h)
    return res


def report(a, b, secs, out):
    rows = collections.defaultdict(float)
    for tid, (name, t1) in b.items():
        t0 = a.get(tid, (name, t1 if tid not in a else a[tid][1]))[1] if tid in a else t1
        rows[name] += (t1 - t0)
    lines = [f"window {secs:.1f} s"]
    total = 0.0
    for name, ms in sorted(rows.items(), key=lambda kv: -kv[1]):
        if ms / secs < 1:
            continue
        total += ms
        lines.append(f"  {ms / secs:7.1f} ms/s  {100 * ms / secs / 1000:5.1f}%  {name}")
    lines.append(f"  total {total / secs:7.1f} ms/s")
    text = "\n".join(lines)
    print(text, flush=True)
    if out:
        open(out, "a", encoding="utf-8").write(text + "\n")


ap = argparse.ArgumentParser()
ap.add_argument("pid", type=int)
ap.add_argument("warmup", type=float)
ap.add_argument("window", type=float)
ap.add_argument("--every", type=float, default=0)
ap.add_argument("--out")
a = ap.parse_args()
time.sleep(a.warmup)
s0 = sample(a.pid)
t0 = time.time()
step = a.every or a.window
prev, tprev = s0, t0
while time.time() - t0 < a.window:
    time.sleep(min(step, a.window - (time.time() - t0)))
    s = sample(a.pid)
    if a.every:
        report(prev, s, time.time() - tprev, a.out)
    prev, tprev = s, time.time()
print("== whole window ==")
report(s0, prev, tprev - t0, a.out)
