"""forever360 (hw58): lifted SPU functions with their SPU registers in C locals.

usage: python -I tools/promote_regs.py [--shadow] [--no-abi] [--barrier] <spu_recomp.c> [...]   promote, in place
       python -I tools/promote_regs.py --restore <spu_recomp.c> [...]               put the file back as it was before

ps3recomp's lifter keeps every SPU register in the context (ctx->gpr[N]) and stores each instruction's result there.
GCC keeps the values in vector registers too (the local store is an array in the same object, so it can tell the two
apart), but every result is still stored, ~2 instructions each with its offset, and under pressure (the SPU has 128
registers, GCC's AltiVec 32) it reloads from those stores. hw56b's console: the sound engine's FFT loop (0x0C1D8),
~50 SPU instructions a pass, compiled to 420 PowerPC instructions, 81 of them vector stores.

Each lifted function is rewritten with its registers in locals (gN, vectors on the console). A register is stored to
the context only where something outside this function's own code may read it before it is written again:
  - a callee: its tree's upward-exposed reads (read before written, through direct calls, transfers and trampolines,
    to a fixed point, each call's must-writes taken off); an indirect call under the SPU ABI reads r1, r3-r10 and r80-r127 (saved at its entry) and
    may write r0 and r2-r79; a stop, an indirect transfer, an interrupt enable or a callee not in the file (a native)
    reads and writes everything. r0 (the link) is stored at every call for the profiler;
  - the code after a call where the callee may write the register (it is loaded again there); under the ABI a
    callee restores r1 and r80-r127, so a caller's locals of those stay right across it;
  - a transfer's target (its upward-exposed reads) and the caller after it;
  - the caller after a return: under the SPU ABI r1, r3 (the result) and r80-r127 (callee-saved), and r0;
  - a stop (everything), the code an interrupt check would resume (what it reads); a halt nothing (it only prints).
A register still needed that way but no longer read here is stored once its last read is past; one needed by nothing
is never stored. Registers are loaded from the context at entry where read before written, and again after a call
where its tree may write them and they are still used. A preferred-word reload (pN = spu_pref_ld(&ctx->gpr[N])) is
dropped where the shadow pN is right on every path (the lifter forgets its shadows at each label), read from the
context where the register isn't dirty, and from the local otherwise. SPU_PREF_CHK (a test build's) is dropped.
The runtime's helpers between calls and exits (local store, channels, MFC) read registers only in diagnostics.
--no-abi: returns and indirect calls keep everything (the analysis of known code stays).
--all: the *_lifted originals too (a shadow check with F360_NATIVE_JOBS=0: else their direct writes look stale).
--skip=<file>: functions (names or SPU addresses, one a line) left as the lifter wrote them.
--barrier: every call stores what is still needed and loads again what is read after it, so no local lives across a
host call (GCC has 12 callee-saved vector registers and would save the rest to its own frame around each call).
A double-precision helper's statement stays on the context (the helper works on the halves in memory): its operands
are stored before it where dirty and its result loaded again after it where read.

--shadow (a PC check build): the same code with every register write also stored through to the context at once, so
the context is always right, and a thread-local set of the registers the normal build would have stale in the context
(written and not stored, or dead by the ABI after a return). Every read of the context the normal build makes (an
entry load, a reload after a call, a kept shadow reload) is checked against that set, every local read against the
context, every dropped shadow against its register, and the dirty set at each call and exit against the analysis.
Failures print "[promote] ..." to stderr (300 at most).

Functions named *_lifted (tools/native_jobs.py's originals of native functions) are left alone. The file as it was is
kept beside it (.prepromote) and each run starts from that copy; restore before running tools/native_jobs.py again.
"""
import os
import re
import sys

ALL = (1 << 128) - 1
MARK = "/* promote_regs.py */"
FN_RE = re.compile(r"^void (\w+_spu_func_[0-9A-F]{8}\w*)\(spu_context\* ctx\) \{$", re.M)
GPR_RE = re.compile(r"ctx->gpr\[(\d+)\]")
GW_RE = re.compile(r"ctx->gpr\[(\d+)\] = (?!=)")
RW_RE = re.compile(r"ctx->gpr\[(\d+)\]( = (?!=))?")
PW_RE = re.compile(r"(?<![\w>.])p(\d+) = (?!=)")
PREF_RE = re.compile(r"^p(\d+) = spu_pref_ld\(&ctx->gpr\[(\d+)\]\);$")
LABEL_RE = re.compile(r"^(loc_[0-9A-F]{8}):$")
GOTO_RE = re.compile(r"goto (loc_[0-9A-F]{8});")
CALLEE_RE = re.compile(r"ctx->host_depth\+\+; (\w+)\(ctx\);")
DIRECT_RE = re.compile(r"SPU_DIRECT\(ctx, [^,]+, (\w+)\)")
TRAMP_RE = re.compile(r"g_spu_trampoline_fn = (\w+);")
HOME_RE = re.compile(r"\bspu_(?:df[a-z]+|frds|fesd)\(")
EXIT_MARKS = ("SPU_DIRECT(", "SPU_RET_V(", "ctx->pc = ", "spu_halt(ctx)", "spu_stop(ctx)", "return;")
INDIRECT = "spu_indirect_branch"


def bits(ns):
    m = 0
    for n in ns:
        m |= 1 << int(n)
    return m


def regs(mask):
    out, n = [], 0
    while mask:
        if mask & 1:
            out.append(n)
        mask >>= 1
        n += 1
    return out


ABI_KEEP = bits([0, 1, 3] + list(range(80, 128)))   # what a caller may read after a return
VOLATILE = ALL & ~ABI_KEEP
ABI_ARGS = bits([0, 1] + list(range(3, 11)) + list(range(80, 128)))   # an indirect call's target: its arguments,
                                                    # and the callee-saved registers it saves at entry
ABI_CLOB = bits([0] + list(range(2, 80)))           # what it may write
PRESERVED = bits([1] + list(range(80, 128)))        # restored by every callee: a caller's locals stay right


def words(mask):
    return ", ".join(f"0x{(mask >> (32 * q)) & 0xFFFFFFFF:08X}u" for q in range(4))


HEADER = MARK + r"""
#if PS3_U128_VMX
typedef __vector unsigned int f360_gt;   /* a union local lives in memory and copies in halves: a vector doesn't */
static inline __attribute__((always_inline)) u128 f360_u(f360_gt v) { u128 r; r._v = v; return r; }
#define F360_U(g) f360_u(g)
#define F360_V(x) ((x)._v)
#define F360_LD(r) (ctx->gpr[r]._v)
#define F360_ST(r, g) (ctx->gpr[r]._v = (g))
#else
typedef u128 f360_gt;
#define F360_U(g) (g)
#define F360_V(x) (x)
#define F360_LD(r) (ctx->gpr[r])
#define F360_ST(r, g) (ctx->gpr[r] = (g))
#endif
static inline uint32_t f360_vpref(u128 v) { return spu_pref_ld(&v); }
"""
SHADOW = r"""#include <stdio.h>
#include <string.h>
#define F360_PROMOTE_SHADOW 1
static void f360_prm_fail(spu_context* ctx, const char* fn, const char* what, int r, int line)
{
    static int n;
    if (n < 300) {
        n++;
        fprintf(stderr, "[promote] %s: %s r%d at line %d (pc 0x%05X img %d)\n", fn, what, r, line,
                (unsigned)(ctx->pc & SPU_LS_MASK), ctx->image_id);
        fflush(stderr);
    }
}
static _Thread_local const void* f360_pctx;
static _Thread_local uint32_t f360_nv[4];   /* stale in the normal build's context */
#define F360_BIT(a, r) ((a)[(r) >> 5] & (1u << ((r) & 31)))
#define F360_SETB(a, r) ((a)[(r) >> 5] |= 1u << ((r) & 31))
#define F360_CLRB(a, r) ((a)[(r) >> 5] &= ~(1u << ((r) & 31)))
#define F360_PCTX() do { if (f360_pctx != (const void*)ctx || ctx->host_depth == 0) { f360_pctx = ctx; memset(f360_nv, 0, sizeof f360_nv); } } while (0)
#define F360_RCHK(r, g) do { if (memcmp(&(g), &ctx->gpr[r], 16)) f360_prm_fail(ctx, __func__, "local differs from the context", r, __LINE__); } while (0)
#define F360_PCHK(r, p) do { if ((p) != ctx->gpr[r]._u32[0]) f360_prm_fail(ctx, __func__, "dropped shadow reload was stale", r, __LINE__); } while (0)
#define F360_NVCHK(r) do { if (F360_BIT(f360_nv, r)) { f360_prm_fail(ctx, __func__, "context read where the normal build has it stale", r, __LINE__); F360_CLRB(f360_nv, r); } } while (0)
#define F360_STC(r, g) do { F360_ST(r, g); F360_CLRB(f360_dm, r); F360_CLRB(f360_nv, r); } while (0)
#define F360_WT(r, g) do { F360_ST(r, g); F360_SETB(f360_dm, r); F360_SETB(f360_nv, r); } while (0)
#define F360_DROP(m0, m1, m2, m3) do { f360_dm[0] &= ~(m0); f360_dm[1] &= ~(m1); f360_dm[2] &= ~(m2); f360_dm[3] &= ~(m3); } while (0)
#define F360_DCHK(m0, m1, m2, m3) do { if ((f360_dm[0] & ~(m0)) | (f360_dm[1] & ~(m1)) | (f360_dm[2] & ~(m2)) | (f360_dm[3] & ~(m3))) f360_prm_fail(ctx, __func__, "dirty set larger than the analysis", -1, __LINE__); } while (0)
#define F360_POISON(m0, m1, m2, m3) do { f360_nv[0] |= (m0); f360_nv[1] |= (m1); f360_nv[2] |= (m2); f360_nv[3] |= (m3); } while (0)
"""


def parse(src):
    """[(name, start, end)] of each function: from its header line to its closing line"""
    out = []
    for m in FN_RE.finditer(src):
        end = src.index("\n}\n", m.end()) + 3
        out.append((m.group(1), m.start(), end))
    return out


def kind(s):
    if LABEL_RE.match(s):
        return "label"
    if "ctx->host_depth++;" in s:
        return "call"
    if any(k in s for k in ("SPU_DIRECT(", "SPU_RET_V(", "return;")):
        return "cexit" if s.startswith("if (") else "exit"
    if s.startswith("goto "):
        return "goto"
    if s.startswith("if (") and GOTO_RE.search(s):
        return "cgoto"
    return "plain"


def exit_class(s):
    """(class, target) of an exit statement"""
    if s.startswith("if (ctx->int_enable && "):
        return "int", None
    if "spu_halt(ctx)" in s:
        return "halt", None
    if "spu_stop(ctx)" in s:
        return "stop", None
    if "SPU_RET_V(" in s:
        return "ret", None
    if "ctx->int_enable = " in s:
        return "ind", None
    m = DIRECT_RE.search(s)
    if m:
        return "xfer", m.group(1)
    m = TRAMP_RE.search(s)
    if m and m.group(1) != INDIRECT:
        return "xfer", m.group(1)
    return "ind", None


class Fn:
    def __init__(self, name, text):
        self.name = name
        lines = text.split("\n")
        assert lines[-1] == "" and lines[-2] == "}", name
        self.head = lines[0]
        body = lines[1:-2]
        self.decl = []
        while body and body[0].startswith("    uint32_t "):
            self.decl.append(body.pop(0))
        self.raw = body
        self.stm = [ln.strip() for ln in body]
        n = self.n = len(self.stm)
        self.k = [kind(s) for s in self.stm]
        labels = {}
        for i, s in enumerate(self.stm):
            m = LABEL_RE.match(s)
            if m:
                labels[m.group(1)] = i
        self.labels = labels
        self.succ = []
        for i, s in enumerate(self.stm):
            out = []
            if self.k[i] not in ("goto", "exit") and i + 1 < n:
                out.append(i + 1)
            if self.k[i] in ("goto", "cgoto"):
                out.append(labels[GOTO_RE.search(s).group(1)])
            self.succ.append(out)
        self.pred = [[] for _ in range(n)]
        for i, ss in enumerate(self.succ):
            for j in ss:
                self.pred[j].append(i)
        self.gw = [bits(GW_RE.findall(s)) for s in self.stm]
        self.gr = [bits(GPR_RE.findall(GW_RE.sub("", s))) for s in self.stm]
        self.pw = [bits(PW_RE.findall(s)) for s in self.stm]
        self.callee = [None] * n
        self.ex = [(None, None)] * n
        for i, s in enumerate(self.stm):
            if self.k[i] == "call":
                m = CALLEE_RE.search(s)
                self.callee[i] = m.group(1) if m else "?"
            elif self.k[i] in ("exit", "cexit"):
                self.ex[i] = exit_class(s)
        self.writes = 0
        for w in self.gw:
            self.writes |= w


def backward(f, transfer):
    """backward union dataflow over f's statements: transfer(i, out) -> in; returns (in, out)"""
    n = f.n
    vin, vout = [0] * n, [0] * n
    work = list(range(n))
    inq = [True] * n
    while work:
        i = work.pop()
        inq[i] = False
        lo = 0
        for j in f.succ[i]:
            lo |= vin[j]
        vout[i] = lo
        li = transfer(i, lo)
        if li != vin[i]:
            vin[i] = li
            for p in f.pred[i]:
                if not inq[p]:
                    inq[p] = True
                    work.append(p)
    return vin, vout


def forward_must(f, transfer):
    """forward intersection dataflow, nothing at entry: transfer(i, in) -> out; returns (in, out)"""
    n = f.n
    vin, vout = [ALL] * n, [ALL] * n
    work = list(range(n - 1, -1, -1))
    inq = [True] * n
    while work:
        i = work.pop()
        inq[i] = False
        if i == 0 or not f.pred[i]:
            v = 0
        else:
            v = ALL
            for p in f.pred[i]:
                v &= vout[p]
        vin[i] = v
        o = transfer(i, v)
        if o != vout[i]:
            vout[i] = o
            for j in f.succ[i]:
                if not inq[j]:
                    inq[j] = True
                    work.append(j)
    return vin, vout


class Program:
    """the file's functions and what each one's tree reads first (ue), always writes (mw) and may write (ws)"""

    def __init__(self, fns, abi, barrier):
        self.fns = fns
        self.abi = abi
        self.barrier = barrier
        self.args = ABI_ARGS if abi else ALL
        self.clob = ABI_CLOB if abi else ALL
        self.ws = self._may_write()
        self.mw = self._must_write()
        self.ue = self._exposed()

    def call_sets(self, c):
        """(reads, must-writes, may-writes) of a call to c"""
        if c == INDIRECT:
            return self.args, 0, self.clob
        if c in self.fns:
            return self.ue[c], self.mw[c], (self.ws[c] & ~PRESERVED) if self.abi else self.ws[c]
        return ALL, 0, ALL

    def _may_write(self):
        ws = {}
        for name, f in self.fns.items():
            w = f.writes
            for i in range(f.n):
                if f.k[i] == "call" and f.callee[i] not in self.fns:
                    w |= self.clob if f.callee[i] == INDIRECT else ALL
                elif f.ex[i][0] in ("stop", "ind"):
                    w = ALL
                elif f.ex[i][0] == "xfer" and f.ex[i][1] not in self.fns:
                    w = ALL
            ws[name] = w
        edges = {name: [f.callee[i] for i in range(f.n) if f.callee[i] in self.fns] +
                       [f.ex[i][1] for i in range(f.n) if f.ex[i][0] in ("xfer", "int") and f.ex[i][1] in self.fns]
                 for name, f in self.fns.items()}
        for name, f in self.fns.items():   # an interrupt check's trampoline target: one of f's own blocks
            for i in range(f.n):
                if f.ex[i][0] == "int":
                    m = TRAMP_RE.search(f.stm[i])
                    if m and m.group(1) in self.fns:
                        edges[name].append(m.group(1))
        changed = True
        while changed:
            changed = False
            for name in self.fns:
                w = ws[name]
                for c in edges[name]:
                    w |= ws[c]
                if w != ws[name]:
                    ws[name] = w
                    changed = True
        return ws

    def _must_write(self):
        mw = {name: ALL for name in self.fns}
        changed = True
        while changed:
            changed = False
            for name, f in self.fns.items():
                if not f.n:
                    continue

                def t(i, v, f=f):
                    if f.k[i] == "call":
                        c = f.callee[i]
                        return v | f.gw[i] | (mw[c] if c in self.fns else 0)
                    return v | f.gw[i]
                vin, vout = forward_must(f, t)
                m = ALL
                for i in range(f.n):
                    cl, tg = f.ex[i]
                    if cl == "ret":
                        m &= vin[i] | f.gw[i]
                    elif cl == "xfer":
                        m &= vin[i] | f.gw[i] | (mw[tg] if tg in self.fns else 0)
                if f.k[-1] not in ("exit", "goto"):
                    m &= vout[-1]
                if m != mw[name]:
                    mw[name] = m
                    changed = True
        return mw

    def _exposed(self):
        ue = {name: 0 for name in self.fns}
        changed = True
        while changed:
            changed = False
            for name, f in self.fns.items():
                if not f.n:
                    continue

                def t(i, lo, f=f):
                    k, gr, gw = f.k[i], f.gr[i], f.gw[i]
                    if k == "call":
                        c = f.callee[i]
                        if c == INDIRECT:
                            r, m = self.args, 0
                        elif c in self.fns:
                            r, m = ue[c], self.mw[c]
                        else:
                            r, m = ALL, 0
                        return gr | ((r | (lo & ~m)) & ~gw)
                    if k in ("exit", "cexit"):
                        cl, tg = f.ex[i]
                        cont = lo if k == "cexit" else 0
                        if cl in ("ret", "halt"):
                            x = 0
                        elif cl == "int":
                            x = lo
                        elif cl == "xfer":
                            x = ue[tg] if tg in self.fns else ALL
                        else:
                            x = ALL
                        return gr | ((x | cont) & ~gw)
                    return gr | (lo & ~gw)
                vin, _ = backward(f, t)
                if vin[0] != ue[name]:
                    ue[name] = vin[0]
                    changed = True
        return ue


def promote(f, prog, shadow):
    n = f.n
    k, pw = f.k, f.pw
    # a double-precision helper works on the halves in memory (lfd/stfd): its statement stays on the context, like
    # the lifter's, as a call that reads its operands and writes its result (stored before, loaded again after where
    # read). A vector local there would add a store and a load-hit-store each way.
    cop = [bool(HOME_RE.search(s)) and k[i] == "plain" for i, s in enumerate(f.stm)]
    gw = [0 if cop[i] else f.gw[i] for i in range(n)]
    gr = [0 if cop[i] else f.gr[i] for i in range(n)]
    abi = prog.abi
    barrier = prog.barrier
    rc, mc, wc = [0] * n, [0] * n, [0] * n
    for i in range(n):
        if k[i] == "call":
            rc[i], mc[i], wc[i] = prog.call_sets(f.callee[i])
            rc[i] |= 1    # the link, for the profiler's reads
        elif cop[i]:
            rc[i], mc[i], wc[i] = f.gr[i], f.gw[i], f.gw[i]
    callish = [k[i] == "call" or cop[i] for i in range(n)]
    bar = [barrier and k[i] == "call" for i in range(n)]
    keep = ABI_KEEP if abi else ALL
    need = [0] * n      # what an exit hands on (an interrupt check: its continuation, below)
    for i in range(n):
        cl, tg = f.ex[i]
        if cl == "ret":
            need[i] = keep
        elif cl == "halt":
            need[i] = 0 if abi else ALL
        elif cl == "xfer":
            need[i] = ((prog.ue[tg] | keep) if tg in prog.fns else ALL) if abi else ALL
        elif cl in ("stop", "ind"):
            need[i] = ALL
    intc = [f.ex[i][0] == "int" for i in range(n)]
    ret = [f.ex[i][0] == "ret" for i in range(n)]

    # preferred-word shadows right on every path
    fgw = f.gw
    v_in, _ = forward_must(f, lambda i, v: (v & ~fgw[i] & ~wc[i]) if k[i] == "call" else ((v & ~fgw[i]) | pw[i]))
    declared_p = bits(re.findall(r"\bp(\d+)\b", " ".join(f.decl)))
    drop = [False] * n
    for i, s in enumerate(f.stm):
        m = PREF_RE.match(s)
        if m:
            r = int(m.group(2))
            assert int(m.group(1)) == r, (f.name, s)
            drop[i] = bool((v_in[i] >> r) & 1 and (declared_p >> r) & 1)
            if drop[i]:
                gr[i] = 0

    # L: read later by this function's own code (a call's may-writes are loaded again after it)
    def t_l(i, lo):
        if callish[i]:
            return gr[i] if bar[i] else gr[i] | (lo & ~wc[i] & ~gw[i])
        if k[i] == "exit":
            return gr[i]
        return gr[i] | (lo & ~gw[i])

    # X: L plus what leaves this code: a callee's reads, the context after a call (the may-writes not always written),
    # an exit's hand-on
    def t_x(i, lo):
        if callish[i]:
            if bar[i]:
                return gr[i] | ((rc[i] | (lo & ~mc[i])) & ~gw[i])
            return gr[i] | ((rc[i] | (lo & wc[i] & ~mc[i]) | (lo & ~wc[i])) & ~gw[i])
        if k[i] == "exit":
            return gr[i] | (need[i] & ~gw[i])
        if k[i] == "cexit":
            return gr[i] | (((lo if intc[i] else need[i]) | lo) & ~gw[i])
        return gr[i] | (lo & ~gw[i])
    l_in, l_out = backward(f, t_l)
    x_in, x_out = backward(f, t_x)

    # dirty: in a local, not in the context; kept only while read here later. A call stores what its callee reads;
    # the rest stays in the locals across it.
    spill = [0] * n
    d_in, d_out = [0] * n, [0] * n
    work = list(range(n - 1, -1, -1))
    inq = [True] * n
    while work:
        i = work.pop()
        inq[i] = False
        v = 0
        for p in f.pred[i]:
            v |= d_out[p] & l_in[i]
        d_in[i] = v
        if callish[i]:
            o = 0 if bar[i] else (v | gw[i]) & ~rc[i] & ~wc[i]
        elif k[i] == "exit":
            o = 0
        else:
            o = v | gw[i]
        if o != d_out[i]:
            d_out[i] = o
            for j in f.succ[i]:
                if not inq[j]:
                    inq[j] = True
                    work.append(j)
    for i in range(n):
        if callish[i]:
            spill[i] = (d_in[i] | gw[i]) & rc[i]
            assert not (d_in[i] & wc[i]), (f.name, i)
        elif intc[i]:
            spill[i] = d_in[i] | gw[i]
        elif k[i] in ("exit", "cexit"):
            spill[i] = (d_in[i] | gw[i]) & need[i]
    est = [dict() for _ in range(n)]    # stored on the edge: still needed, no longer read here
    edrop = [dict() for _ in range(n)]  # forgotten on the edge: needed by nothing
    for i in range(n):
        for j in f.succ[i]:
            est[i][j] = d_out[i] & ~l_in[j] & x_in[j]
            edrop[i][j] = d_out[i] & ~l_in[j] & ~x_in[j]
    tail = d_out[n - 1] if n and k[n - 1] not in ("exit", "goto") else 0
    poison = [(VOLATILE if (abi and ret[i]) else 0) for i in range(n)]

    # loads: a local is loaded where something reads it (code or a store) before it is written
    def t_ld(i, lo):
        after = lo
        for j in f.succ[i]:
            after |= est[i][j]
        if i == n - 1:
            after |= tail
        if callish[i]:
            if bar[i]:
                return gr[i] | (spill[i] & ~gw[i])
            return gr[i] | ((spill[i] | (after & ~wc[i])) & ~gw[i])
        if k[i] == "exit":
            return gr[i] | (spill[i] & ~gw[i])
        return gr[i] | ((spill[i] | after) & ~gw[i])
    ld_in, ld_out = backward(f, t_ld)

    mk = "F360_STC" if shadow else "F360_ST"

    def store(mask):
        return "".join(f"{mk}({r}, g{r}); " for r in regs(mask))

    def edge_text(i, j):
        t = store(est[i].get(j, 0))
        if shadow and edrop[i].get(j, 0):
            t += f"F360_DROP({words(edrop[i][j])}); "
        return t

    used = 0
    for i in range(n):
        used |= (0 if cop[i] else f.gr[i]) | gw[i]
    out = [f.head]
    out += f.decl
    if used:
        out.append("    f360_gt " + ", ".join(f"g{r}" for r in regs(used)) + ";")
    if shadow:
        out.append("    uint32_t f360_dm[4] = {0, 0, 0, 0};")
        out.append("    F360_PCTX();")
    if n and ld_in[0]:
        if shadow and ld_in[0] & l_in[0]:   # a load only for a later store-back may read a stale register harmlessly
            out.append("    " + " ".join(f"F360_NVCHK({r});" for r in regs(ld_in[0] & l_in[0])))
        out.append("    " + "".join(f"g{r} = F360_LD({r}); " for r in regs(ld_in[0])).rstrip())
    st = {"dropped": 0, "ctx": 0, "local": 0, "calls": 0, "spilled": 0, "exits": 0, "exitstores": 0, "edge": 0,
          "cops": 0, "fns": 1}
    for i, (raw, s) in enumerate(zip(f.raw, f.stm)):
        ind = raw[:len(raw) - len(raw.lstrip())]
        if s.startswith("SPU_PREF_CHK("):
            continue
        if LABEL_RE.match(s):
            out.append(raw)
            continue
        m = PREF_RE.match(s)
        if m:
            gn = int(m.group(2))
            if drop[i]:
                st["dropped"] += 1
                if shadow:
                    out.append(f"{ind}F360_PCHK({gn}, p{gn});")
            elif not (d_in[i] >> gn) & 1:
                st["ctx"] += 1
                if shadow:
                    out.append(f"{ind}F360_NVCHK({gn});")
                out.append(raw)
            else:
                st["local"] += 1
                if shadow:
                    out.append(f"{ind}F360_RCHK({gn}, g{gn});")
                out.append(f"{ind}p{gn} = f360_vpref(F360_U(g{gn}));")
            if i + 1 < n:
                e = edge_text(i, i + 1)
                if e:
                    st["edge"] += e.count("F360_ST")
                    out.append(ind + e.rstrip())
            continue
        if shadow and gr[i]:
            out.append(ind + " ".join(f"F360_RCHK({r}, g{r});" for r in regs(gr[i])))
        t = vec_stmt(s, (f.gr[i] | f.gw[i]) if cop[i] else 0)
        if cop[i]:
            st["cops"] += 1
            sp = store(spill[i])
            if shadow and rc[i]:
                sp += " ".join(f"F360_NVCHK({r});" for r in regs(rc[i])) + " "
            rl = ld_out[i] & wc[i] & used
            rlt = "".join(f"g{r} = F360_LD({r}); " for r in regs(rl))
            if shadow:
                rlt = "".join(f"F360_CLRB(f360_dm, {r}); F360_CLRB(f360_nv, {r}); " for r in regs(wc[i])) + rlt
            t = sp + t + (" " + rlt.rstrip() if rlt else "")
        elif k[i] == "call":
            st["calls"] += 1
            st["spilled"] += len(regs(spill[i]))
            sp = store(spill[i])
            if shadow:
                sp = f"F360_DCHK({words(d_in[i] | gw[i])}); " + sp
            rl = ld_out[i] & (ALL if bar[i] else wc[i]) & used
            rlt = "".join(f"g{r} = F360_LD({r}); " for r in regs(rl))
            if shadow and rl & l_out[i]:
                rlt = " ".join(f"F360_NVCHK({r});" for r in regs(rl & l_out[i])) + " " + rlt
            assert t.count("ctx->host_depth++;") == 1 and t.count("spu_img_restore(ctx, _si);") == 1, (f.name, s)
            t = t.replace("ctx->host_depth++;", sp + "ctx->host_depth++;")
            t = t.replace("spu_img_restore(ctx, _si);", "spu_img_restore(ctx, _si); " + rlt.rstrip())
        elif k[i] in ("exit", "cexit"):
            at = min(t.find(x) for x in EXIT_MARKS if t.find(x) >= 0)
            sp = store(spill[i])
            if not intc[i]:
                st["exits"] += 1
                st["exitstores"] += len(regs(spill[i]))
            if shadow:
                sp = f"F360_DCHK({words(d_in[i] | gw[i])}); " + sp
                if poison[i]:
                    sp += f"F360_POISON({words(poison[i])}); "
            if sp:
                if k[i] == "exit" and at == 0:
                    t = "{ " + sp + t + " }"
                else:
                    t = t[:at] + sp + t[at:]
        elif k[i] in ("goto", "cgoto"):
            j = f.labels[GOTO_RE.search(s).group(1)]
            e = edge_text(i, j)
            if e:
                st["edge"] += e.count("F360_ST")
                g = GOTO_RE.search(t)
                t = t[:g.start()] + "{ " + e + t[g.start():g.end()] + " }" + t[g.end():]
        if shadow and gw[i] and k[i] not in ("call", "exit"):
            t = t + " " + " ".join(f"F360_WT({r}, g{r});" for r in regs(gw[i]))
        out.append(ind + t)
        if k[i] not in ("goto", "exit") and i + 1 < n:
            e = edge_text(i, i + 1)
            if e:
                st["edge"] += e.count("F360_ST")
                out.append(ind + e.rstrip())
    if tail:
        out.append("        " + store(tail).rstrip())
    out.append("}")
    out.append("")
    res = "\n".join(out)
    kept = sum(f.stm[i].count("ctx->gpr[") for i in range(n) if cop[i])   # kept shadow reloads and context ops
    assert res.count("ctx->gpr[") == res.count("spu_pref_ld(&ctx->gpr[") + kept, f.name
    return res, st


def vec_stmt(s, hm=0):
    """a statement with its registers as locals: writes take the result's vector, reads wrap the local; the homed
    registers (hm) stay in the context"""
    out, i = [], 0
    while True:
        m = RW_RE.search(s, i)
        if not m:
            out.append(s[i:])
            return "".join(out)
        out.append(s[i:m.start()])
        r = m.group(1)
        if (hm >> int(r)) & 1:
            if not m.group(2):
                out.append(m.group(0))
                i = m.end()
                continue
        elif not m.group(2):
            out.append(f"F360_U(g{r})")
            i = m.end()
            continue
        j, d = m.end(), 0
        while s[j] != ";" or d:
            if s[j] in "([{":
                d += 1
            elif s[j] in ")]}":
                d -= 1
            j += 1
        rhs = GPR_RE.sub(lambda mm: mm.group(0) if (hm >> int(mm.group(1))) & 1 else f"F360_U(g{mm.group(1)})",
                         s[m.end():j])
        if (hm >> int(r)) & 1:
            out.append(f"ctx->gpr[{r}] = {rhs}")
        else:
            out.append(f"g{r} = F360_V({rhs})")
        i = j


def run(path, shadow, abi, barrier, skip=(), with_lifted=False):
    pre = path + ".prepromote"
    if not os.path.exists(pre):
        with open(path, "rb") as a, open(pre, "wb") as b:
            b.write(a.read())
    src = open(pre, encoding="utf-8").read()
    assert MARK not in src, pre
    spans = parse(src)
    fns = {}
    for name, s, e in spans:
        if name.endswith("_lifted") and not with_lifted:
            continue
        fns[name] = Fn(name, src[s:e])
    prog = Program(fns, abi, barrier)
    out, last = [], 0
    stats = {}
    for name, s, e in spans:
        if name not in fns or name in skip or name.rsplit("_", 1)[-1] in skip:
            continue
        out.append(src[last:s])
        text, st = promote(fns[name], prog, shadow)
        out.append(text)
        for a, b in st.items():
            stats[a] = stats.get(a, 0) + b
        last = e
    out.append(src[last:])
    res = "".join(out)
    inc = res.index('#include "spu_helpers.h"\n') + len('#include "spu_helpers.h"\n')
    res = res[:inc] + HEADER + (SHADOW if shadow else "") + res[inc:]
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(res)
    print(f"{path}: {stats.get('fns', 0)} of {len(fns)} functions promoted{' (shadow checks)' if shadow else ''}{'' if abi else ' (no ABI)'}; "
          f"{stats.get('calls', 0)} calls storing {stats.get('spilled', 0)} registers, {stats.get('exits', 0)} exits "
          f"storing {stats.get('exitstores', 0)}, {stats.get('edge', 0)} stores past last reads, "
          f"{stats.get('cops', 0)} context ops; shadow reloads "
          f"{stats.get('dropped', 0)} dropped, {stats.get('ctx', 0)} from the context, {stats.get('local', 0)} from a local")


def restore(path):
    pre = path + ".prepromote"
    if os.path.exists(pre):
        with open(pre, "rb") as a, open(path, "wb") as b:
            b.write(a.read())
        os.remove(pre)
        print(f"{path}: restored")


if __name__ == "__main__":
    args = sys.argv[1:]
    if args and args[0] == "--restore":
        for p in args[1:]:
            restore(p)
    else:
        shadow = "--shadow" in args
        abi = "--no-abi" not in args
        barrier = "--barrier" in args
        skip = set()
        for a in args:
            if a.startswith("--skip="):
                skip |= {ln.split()[0] for ln in open(a[7:], encoding="utf-8") if ln.strip() and not ln.startswith("#")}
        for p in [a for a in args if not a.startswith("--")]:
            run(p, shadow, abi, barrier, skip, "--all" in args)
