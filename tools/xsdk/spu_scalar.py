#!/usr/bin/env python3
"""Scalar code for the scalar work of the lifted SPU code (journey360, round 10).

The SPU has only vector registers: an index, a float read from an array or a compare for a branch sits in lane 0 of
one, and is loaded by a quadword load and a rotate, stored by a quadword load, an insert and a store. The lift keeps
that, and on the Xenon each value that goes from a vector register to an address or a branch is a load-hit-store: half
of the time of most jobs went to those (tools/jobcost).

This pass takes each function of a lifted image with promoted registers (promote_regs.py --barrier), puts it into
single assignment form and generates it again from what is needed: the vectors that are stored or passed on whole stay
vectors; a lane that is needed as an address, a condition, an integer or a float is computed as one, in the integer
and float units, back to the loads. The idioms: rotqby(lq x, x) is a word load; shufb(v, lq x, cwd x) with stq x a word
store; fi(x, frest x) a reciprocal; csflt a table for small integers (int to float is a load-hit-store too).
A lane that can only come from a vector goes through a slot of the stack once.

Results agree with the lift's up to float rounding: tools/jobcost/run.sh replays recorded jobs through both.

Usage: spu_scalar.py <spu_recomp.c> <out.c> [--elf <image.elf>] [--only f1,f2] [--skip f1,f2]"""
import re
import struct
import sys

M32 = 0xFFFFFFFF
INF = 10 ** 9
EXTRACT = 48

HELP = r"""
/* spu_scalar.py */
/* J360_SPU_KCHECK (a test): the quadwords of the image taken for constants, looked at where they are used */
#ifdef J360_SPU_KCHECK
static __attribute__((noinline)) void f360_kchk(spu_context* ctx, const char* fn, uint32_t a, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    const uint32_t* q = (const uint32_t*)((const uint8_t*)ctx->ls_vec + a);
    static int n;
    if ((q[0] != w0 || q[1] != w1 || q[2] != w2 || q[3] != w3) && n++ < 20)
        fprintf(stderr, "[spu] KCHECK %s: 0x%X is %08X %08X %08X %08X, taken for %08X %08X %08X %08X\n", fn, a, q[0], q[1], q[2], q[3], w0, w1, w2, w3);
}
#define F360_KCHK(a, w0, w1, w2, w3) f360_kchk(ctx, __func__, (a), (w0), (w1), (w2), (w3))
#else
#define F360_KCHK(a, w0, w1, w2, w3) ((void)0)
#endif
/* f360_ft: a float in a register. The images whose vectors saturate (j360_spu_saturate.h: they divide by zero, and an
 * infinity times zero would stay a NaN for good) hold them as doubles, which no product of theirs overflows, and clamp
 * where one is stored; the Xenon's double operations cost what its single ones do. */
#ifdef J360_SPU_SATURATE_H
typedef double f360_ft;
#else
typedef float f360_ft;
#endif
#if PS3_U128_VMX && (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__))
#define F360_SLST(s, g) __asm__("stvx %1,%y0" : "=Z"(s) : "v"(g))
static inline __attribute__((always_inline)) uint32_t f360_slld(const f360_gt* s, int k)
{ uint32_t v; __asm__("lwz%U1%X1 %0,%1" : "=r"(v) : "m"(((const uint32_t*)s)[k])); return v; }
static inline __attribute__((always_inline)) float f360_slf(const f360_gt* s, int k)
{ float v; __asm__("lfs%U1%X1 %0,%1" : "=f"(v) : "m"(((const float*)s)[k])); return v; }
#define F360_VNZ(g, k) vec_any_ne(spu__splat32((g), (k)), ((__vector unsigned int){ 0, 0, 0, 0 }))
#define F360_VNZH(g, k) vec_any_ne(spu__splat16((g), 2 * (k) + 1), ((__vector unsigned short){ 0, 0, 0, 0, 0, 0, 0, 0 }))
#ifdef J360_XENON_EST   /* a test: the estimates no better than the Xenon's (spu_helpers_vmx.h) */
static inline float f360_cut(float r, uint32_t m) { uint32_t b; memcpy(&b, &r, 4); b &= m; memcpy(&r, &b, 4); return r; }
static inline float f360_fres(float x) { float r; __asm__("fres %0,%1" : "=f"(r) : "f"(x)); return f360_cut(r, 0xFFFF8000u); }
static inline float f360_frsq(float x) { double r; __asm__("frsqrte %0,%1" : "=d"(r) : "d"((double)x)); return f360_cut((float)r, 0xFFFC0000u); }
#else
static inline __attribute__((always_inline)) float f360_fres(float x) { float r; __asm__("fres %0,%1" : "=f"(r) : "f"(x)); return r; }
static inline __attribute__((always_inline)) float f360_frsq(float x) { double r; __asm__("frsqrte %0,%1" : "=d"(r) : "d"((double)x)); return (float)r; }
#endif
static inline __attribute__((always_inline)) f360_ft f360_trunc(f360_ft x)
{ double r; __asm__("fctidz %0,%1\n\tfcfid %0,%0" : "=&d"(r) : "d"((double)x)); return (f360_ft)r; }
static inline __attribute__((always_inline)) f360_gt f360_rotv(f360_gt g, uint32_t n)
{ return (f360_gt)vec_perm((__vector unsigned char)g, (__vector unsigned char)g, vec_lvsl(0, (const unsigned char*)(uintptr_t)(n & 15u))); }
#define F360_ROTV(g, n) f360_rotv((g), (n))
#define F360_K(a, b, c, d) ((__vector unsigned int){ (a), (b), (c), (d) })
#define F360_PERM(a, b, c) ((f360_gt)vec_perm((__vector unsigned char)(a), (__vector unsigned char)(b), (__vector unsigned char)(c)))
/* the insertion controls: bytes 16..31, and the preferred slot's 1, 2, 4 or 8 bytes where they go */
extern const __vector unsigned int g_f360_ctl1[16], g_f360_ctl2[8], g_f360_ctl4[4], g_f360_ctl8[2];
#define F360_CTL1(a) (g_f360_ctl1[(a) & 15u])
#define F360_CTL2(a) (g_f360_ctl2[((a) >> 1) & 7u])
#define F360_CTL4(a) (g_f360_ctl4[((a) >> 2) & 3u])
#define F360_CTL8(a) (g_f360_ctl8[((a) >> 3) & 1u])
/* a > b ? x : y */
static inline __attribute__((always_inline)) f360_ft f360_gsel(f360_ft a, f360_ft b, f360_ft x, f360_ft y)
{ f360_ft r; __asm__("fsel %0,%1,%3,%2" : "=f"(r) : "f"(b - a), "f"(x), "f"(y)); return r; }
#define F360_KEEP(p) __asm__("" : "+b"(p))
#else
#define F360_SLST(s, g) ((s) = (g))
static inline uint32_t f360_slld(const f360_gt* s, int k) { return ((const u128*)s)->_u32[k]; }
static inline float f360_slf(const f360_gt* s, int k) { float f; memcpy(&f, &((const u128*)s)->_u32[k], 4); return f; }
#define F360_VNZ(g, k) (f360_slld(&(g), (k)) != 0)
#define F360_VNZH(g, k) ((uint16_t)f360_slld(&(g), (k)) != 0)
static inline float f360_fres(float x) { return 1.0f / x; }
static inline float f360_frsq(float x) { return 1.0f / __builtin_sqrtf(x); }
static inline f360_ft f360_gsel(f360_ft a, f360_ft b, f360_ft x, f360_ft y) { return a > b ? x : y; }
static inline f360_ft f360_trunc(f360_ft x) { return (f360_ft)__builtin_trunc((double)x); }
static inline u128 f360_k(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { u128 r; r._u32[0] = a; r._u32[1] = b; r._u32[2] = c; r._u32[3] = d; return r; }
#define F360_K(a, b, c, d) f360_k((a), (b), (c), (d))
#define F360_PERM(a, b, c) F360_V(spu_shufb(F360_U(a), F360_U(b), F360_U(c)))
#define F360_ROTV(g, n) F360_V(spu_rotqby(F360_U(g), spu_pref_u32(n)))
#define F360_CTL1(a) F360_V(spu_cbd(spu_pref_u32(a), 0))
#define F360_CTL2(a) F360_V(spu_chd(spu_pref_u32(a), 0))
#define F360_CTL4(a) F360_V(spu_cwd(spu_pref_u32(a), 0))
#define F360_CTL8(a) F360_V(spu_cdd(spu_pref_u32(a), 0))
#define F360_KEEP(p) ((void)0)
#endif
#ifdef J360_SPU_SATURATE_H
#define F360_FMA(a, b, c) __builtin_fma((a), (b), (c))
#define F360_FABS(a) __builtin_fabs(a)
#else
#define F360_FMA(a, b, c) __builtin_fmaf((a), (b), (c))
#define F360_FABS(a) __builtin_fabsf(a)
#endif
#define F360_SI static inline __attribute__((always_inline))
F360_SI float f360_c(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
F360_SI uint32_t f360_lw(const uint8_t* ls, uint32_t a) { return *(const uint32_t*)(ls + (a & 0x3FFFCu)); }
F360_SI float f360_lf(const uint8_t* ls, uint32_t a) { return *(const float*)(ls + (a & 0x3FFFCu)); }
F360_SI uint32_t f360_lwk(const uint8_t* ls, uint32_t a, int k) { return ((const uint32_t*)(ls + (a & 0x3FFF0u)))[k]; }
F360_SI float f360_lfk(const uint8_t* ls, uint32_t a, int k) { return ((const float*)(ls + (a & 0x3FFF0u)))[k]; }
/* the word at byte r & 15 of the quadword at a, going round at its end */
F360_SI uint32_t f360_lwr(const uint8_t* ls, uint32_t a, uint32_t r) { return *(const uint32_t*)(ls + ((a & 0x3FFF0u) | (r & 12u))); }
F360_SI float f360_lfr(const uint8_t* ls, uint32_t a, uint32_t r) { return *(const float*)(ls + ((a & 0x3FFF0u) | (r & 12u))); }
F360_SI uint32_t f360_lhr(const uint8_t* ls, uint32_t a, uint32_t r)
{ const uint8_t* q = ls + (a & 0x3FFF0u); return (uint32_t)*(const uint16_t*)(q + (r & 14u)) << 16 | *(const uint16_t*)(q + ((r + 2u) & 14u)); }
F360_SI uint32_t f360_lbr(const uint8_t* ls, uint32_t a, uint32_t r)
{ const uint8_t* q = ls + (a & 0x3FFF0u); return (uint32_t)q[r & 15u] << 24 | (uint32_t)q[(r + 1u) & 15u] << 16 | (uint32_t)q[(r + 2u) & 15u] << 8 | q[(r + 3u) & 15u]; }
F360_SI uint32_t f360_lb1(const uint8_t* ls, uint32_t a) { return ls[a & 0x3FFFFu]; }
F360_SI uint32_t f360_lh1(const uint8_t* ls, uint32_t a) { return *(const uint16_t*)(ls + (a & 0x3FFFEu)); }
F360_SI uint32_t f360_lb1r(const uint8_t* ls, uint32_t a, uint32_t r) { return ls[(a & 0x3FFF0u) | (r & 15u)]; }
F360_SI uint32_t f360_lh1r(const uint8_t* ls, uint32_t a, uint32_t r) { return *(const uint16_t*)(ls + ((a & 0x3FFF0u) | (r & 14u))); }
F360_SI void f360_sw(uint8_t* ls, uint32_t a, uint32_t v) { *(uint32_t*)(ls + (a & 0x3FFFCu)) = v; }
#ifdef J360_SPU_SATURATE_H
F360_SI float f360_fr(f360_ft v)
{ v = f360_gsel(v, 3.4028234663852886e38, 3.4028234663852886e38, v); return (float)f360_gsel(-3.4028234663852886e38, v, -3.4028234663852886e38, v); }
#else
#define f360_fr(v) (v)
#endif
F360_SI void f360_sf(uint8_t* ls, uint32_t a, f360_ft v) { *(float*)(ls + (a & 0x3FFFCu)) = f360_fr(v); }
F360_SI void f360_sh(uint8_t* ls, uint32_t a, uint32_t v) { *(uint16_t*)(ls + (a & 0x3FFFEu)) = (uint16_t)v; }
F360_SI void f360_sb(uint8_t* ls, uint32_t a, uint32_t v) { ls[a & 0x3FFFFu] = (uint8_t)v; }
F360_SI void f360_swr(uint8_t* ls, uint32_t a, uint32_t r, uint32_t v) { *(uint32_t*)(ls + ((a & 0x3FFF0u) | (r & 12u))) = v; }
F360_SI void f360_sfr(uint8_t* ls, uint32_t a, uint32_t r, f360_ft v) { *(float*)(ls + ((a & 0x3FFF0u) | (r & 12u))) = f360_fr(v); }
F360_SI void f360_swk(uint8_t* ls, uint32_t a, int k, uint32_t v) { ((uint32_t*)(ls + (a & 0x3FFF0u)))[k] = v; }
F360_SI void f360_sfk(uint8_t* ls, uint32_t a, int k, f360_ft v) { ((float*)(ls + (a & 0x3FFF0u)))[k] = f360_fr(v); }
extern const float g_f360_i2f[2048];
static __attribute__((noinline)) float f360_i2f_slow(int32_t v) { return (float)v; }
static __attribute__((noinline)) float f360_u2f_slow(uint32_t v) { return (float)v; }
F360_SI f360_ft f360_i2f(uint32_t v) { return __builtin_expect(v < 2048u, 1) ? g_f360_i2f[v] : f360_i2f_slow((int32_t)v); }
F360_SI f360_ft f360_u2f(uint32_t v) { return __builtin_expect(v < 2048u, 1) ? g_f360_i2f[v] : f360_u2f_slow(v); }
F360_SI uint32_t f360_f2i(f360_ft v) { return (uint32_t)(int32_t)v; }
F360_SI uint32_t f360_f2u(f360_ft v) { return v <= 0.0f ? 0u : v >= (f360_ft)4294967296.0 ? 0xFFFFFFFFu : (uint32_t)v; }
F360_SI uint32_t f360_f2b(float v) { uint32_t b; memcpy(&b, &v, 4); return b; }
F360_SI float f360_b2f(uint32_t b) { float v; memcpy(&v, &b, 4); return v; }
/* 1/x to 1/2^16, large but finite at 0 as the SPU has it */
F360_SI f360_ft f360_rcp(f360_ft x)
{
    f360_ft r = f360_fres((float)x);
    const f360_ft a = F360_FABS(r);
    r = f360_gsel(a, 1.0e37f, 1.0e37f, r);
    return r + r * (1.0f - x * r);
}
/* 1/sqrt|x| */
F360_SI f360_ft f360_rsq(f360_ft x)
{
    x = F360_FABS(x);
    x = f360_gsel(x, 1.0e-37f, x, 1.0e-37f);
    f360_ft r = f360_frsq((float)x);
    r = r + 0.5f * r * (1.0f - x * r * r);
    return r + 0.5f * r * (1.0f - x * r * r);
}
"""

RE_FN = re.compile(r'^(?:static )?void (\w+)\(spu_context\* ctx\) \{$')
RE_CHK = re.compile(r'^if \(ctx->int_enable && \(ctx->event_status & ctx->event_mask\)\) \{.*return; \}$')
RE_G = re.compile(r'^g(\d+) = F360_V\(spu_(\w+)\((.*)\)\);$')
RE_LD = re.compile(r'\bg(\d+) = F360_LD\((\d+)\);')
RE_K = re.compile(r'^const u128 (lsb_\d+) = spu_lsb_mask\(F360_U\(g(\d+)\)\);$')
RE_GK = re.compile(r'^g(\d+) = F360_V\((lsb_\d+)\);$')
RE_P = re.compile(r'^p(\d+) = (.*);$')
RE_W = re.compile(r'^spu_ls_write128\(ctx, (.*), F360_U\(g(\d+)\)\);$')
RE_WC = re.compile(r'^spu_ls_write128\(ctx, (.*), ctx->gpr\[(\d+)\]\);$')
RE_STS = re.compile(r'^(?:F360_ST\(\d+, g\d+\); ?)+$')
RE_ST1 = re.compile(r'F360_ST\((\d+), g(\d+)\);')
RE_IF = re.compile(r'^if \((\(uint16_t\))?p(\d+) (==|!=) 0\) (.*)$')
RE_GOTO = re.compile(r'^(?:goto (loc_\w+);|\{ ((?:F360_ST\(\d+, g\d+\); ?)*)goto (loc_\w+); \})$')
TOK = re.compile(r'\b([gp])(\d+)\b')
ARG = re.compile(r'^F360_U\(g(\d+)\)$')
RE_LIT = re.compile(r'^\(uint32_t\)\(int32_t\)\((-?(?:0x[0-9A-Fa-f]+|\d+))\)$')
RE_ILA = re.compile(r'^\(\(uint32_t\)\((-?(?:0x[0-9A-Fa-f]+|\d+))\) & 0x3FFFFu\)$')
RE_ILHU = re.compile(r'^\(\(uint32_t\)\(uint16_t\)\((0x[0-9A-Fa-f]+|\d+)\) << 16\)$')

# word by word: a lane's result needs the same lane of the operands, and the lifter's own word expression does for it
WORDWISE = set('a sf ai sfi and andi or ori xor xori nor nand andc orc eqv shli shl rotmi rotmai rotm rotma roti rot mpy mpyu '
               'mpyi mpyui mpyh mpys ceq ceqi cgt cgti clgt clgti xshw iohl addx sfx cg bg'.split())
CMP = {'ceq': '==', 'cgt': 'gt', 'clgt': 'ugt', 'ceqi': '==i', 'cgti': 'gti', 'clgti': 'ugti'}


class Bail(Exception):
    pass


class Val:
    n = 0

    def __init__(self, kind, block, pos, **kw):
        Val.n += 1
        self.id = Val.n
        self.kind, self.block, self.pos = kind, block, pos
        self.op = self.args = self.regs = self.imm = self.expr = self.ps = self.comp = self.reg = None
        self.addr = None
        self.ops = []
        self.reps = {}                 # rep key -> name
        self.V = False
        self.gv = None                 # a p phi's register value
        self.__dict__.update(kw)


def num(s):
    s = s.strip()
    return int(s, 0) if re.match(r'^-?(0x[0-9A-Fa-f]+|\d+)$', s) else None


def split_args(s):
    out, d, c = [], 0, ''
    for ch in s:
        if ch == ',' and d == 0:
            out.append(c.strip())
            c = ''
            continue
        d += ch == '('
        d -= ch == ')'
        c += ch
    if c.strip():
        out.append(c.strip())
    return out


class Image:
    """the image's constants: absolute quadwords no absolute store touches"""

    def __init__(self, path, src):
        self.seg = []
        self.written = {int(x, 16) & ~15 for x in re.findall(r'spu_ls_write128\(ctx, (0x[0-9A-Fa-f]+),', src)}
        if path:
            d = open(path, 'rb').read()
            if d[:4] == b'\x7fELF':
                off, n = struct.unpack_from('>I', d, 28)[0], struct.unpack_from('>H', d, 44)[0]
                for i in range(n):
                    t, o, va, pa, fs, ms, fl, al = struct.unpack_from('>8I', d, off + 32 * i)
                    if t == 1:
                        self.seg.append((va, d[o:o + fs]))

    def quad(self, a):
        a &= 0x3FFF0
        if a in self.written:
            return None
        for va, b in self.seg:
            if va <= a and a + 16 <= va + len(b):
                return struct.unpack_from('>4I', b, a - va)
        return None


class Func:
    def __init__(self, name, lines, image, stat):
        self.name, self.image, self.stat = name, image, stat
        self.items = self.parse(lines)
        self.build()
        self.defs = {}                  # position -> [text]
        self.names = {}                 # name -> type
        self.edge = []                  # (phi, rep key)
        self.slots = 0
        self.kused = {}
        self.memo, self.opened, self.deps, self.users = {}, {}, [], {}
        self.work = []
        self.depths()

    # ---- the statements ----
    def parse(self, lines):
        out, i = [], 0
        for l in lines:
            s = l.strip()
            if not s or s.startswith('SPU_PREF_CHK(') or s in ('/* nop */;', '/* branch hint (ignored) */;') or RE_CHK.match(s):
                continue
            if re.match(r'^(uint32_t p\d|f360_gt g\d)', s):
                continue
            m = re.match(r'^(loc_\w+):$', s)
            if m:
                out.append(('label', m[1]))
                continue
            m = re.match(r'^(?:g\d+ = F360_LD\(\d+\); ?)+$', s)
            if m:
                out += [('ld', int(a), int(b)) for a, b in RE_LD.findall(s)]
                continue
            m = re.match(r'^(g\d+ = F360_V\(spu_link\([^)]*\)\);) (\{.*)$', s)
            rest = None
            if m:
                s, rest = m[1], m[2]
            m = re.match(r'^p(\d+) = (spu_(?:rdch_u32|rchcnt)\(ctx, \w+\)); g(\d+) = F360_V\(spu_\w+\(p(\d+)\)\);$', s)
            if m and m[1] == m[3] == m[4]:                  # a channel read: a word and nothing around it
                out.append(('px', int(m[1]), m[2]))
                out.append(('g', int(m[1]), 'pword', [], [], ['p' + m[1]]))
                continue
            m = re.match(r'^\{ uint32_t _tg = p(\d+); g(\d+) = (F360_V\(spu_link\((0x[0-9A-F]+)\)\)); (.*)$', s)
            if m:                                           # an indirect call: its target is read before the link is set
                out.append(('px', 'tg', 'p' + m[1]))
                self.one('g%s = %s;' % (m[2], m[3]), out)
                self.opaque('{ const uint32_t _tg = @TG@; ' + m[5], out)
                continue
            self.one(s, out)
            if rest:
                self.opaque(rest, out)
        return out

    def opaque(self, s, out):
        lds = [(int(a), int(b)) for a, b in RE_LD.findall(s)]
        s = RE_LD.sub('', s)
        if re.search(r'\b[gp]\d+ = ', s) or 'goto ' in s:
            raise Bail('statement ' + s[:80])
        out.append(('opaque', s))
        out += [('ld', a, b) for a, b in lds]

    def one(self, s, out):
        m = RE_G.match(s)
        if m:
            n, op, a = int(m[1]), m[2], m[3]
            if op == 'ls_read128':
                out.append(('lsr', n, a[5:]))
                return
            if 'ctx' in a:
                self.gdef_opaque(n, s, out)
                return
            args = split_args(a)
            regs, imm = [], []
            for x in args:
                r = ARG.match(x)
                if r:
                    regs.append(int(r[1]))
                elif num(x) is not None:
                    imm.append(num(x))
                else:
                    self.gdef_opaque(n, s, out)
                    return
            out.append(('g', n, op, regs, imm, args))
            return
        m = RE_K.match(s)
        if m:
            out.append(('k', m[1], int(m[2])))
            return
        m = RE_GK.match(s)
        if m:
            out.append(('gk', int(m[1]), m[2]))
            return
        m = RE_P.match(s)
        if m:
            n, e = int(m[1]), m[2]
            v = re.match(r'^f360_vpref\(F360_U\(g(\d+)\)\)$', e)
            if v:
                out.append(('vp', n, int(v[1])))
                return
            v = re.match(r'^spu_pref_ld\(&ctx->gpr\[(\d+)\]\)$', e)
            if v:
                out.append(('pctx', n, int(v[1])))
                return
            v = re.match(r'^spu_ls_pref32\(ctx, (.*)\)$', e)
            if v:
                out.append(('lsp', n, v[1]))
                return
            if 'ctx' in e or ';' in e or re.search(r'\bg\d+\b', e):
                raise Bail('statement ' + s[:80])
            out.append(('p', n, e))
            return
        m = RE_W.match(s)
        if m:
            out.append(('lsw', m[1], int(m[2])))
            return
        m = RE_WC.match(s)
        if m:
            out.append(('lswc', m[1], int(m[2])))
            return
        if RE_STS.match(s):
            out += [('st', int(a), int(b)) for a, b in RE_ST1.findall(s)]
            return
        m = re.match(r'^goto (loc_\w+);$', s)
        if m:
            out.append(('goto', m[1]))
            return
        m = RE_IF.match(s)
        if m:
            t = RE_GOTO.match(m[4])
            if t:
                st = [(int(a), int(b)) for a, b in RE_ST1.findall(t[2] or '')]
                out.append(('if', bool(m[1]), int(m[2]), m[3], st, t[1] or t[3], None))
                return
            if 'goto' not in m[4] and not re.search(r'\b[gp]\d+ = ', m[4]):
                out.append(('if', bool(m[1]), int(m[2]), m[3], [], None, m[4]))
                return
        if s.startswith('SPU_RET_V('):
            out.append(('ret', s))
            return
        self.opaque(s, out)

    def gdef_opaque(self, n, s, out):
        """a register written by something with the context in it (a channel read)"""
        e = s[s.index('=') + 1:].strip()
        out.append(('gx', n, e))

    # ---- blocks and single assignment ----
    def build(self):
        blocks, cur = [], None

        def start(label=None):
            b = dict(id=len(blocks), label=label, items=[], preds=[], succ=[], defs={}, phis={}, start=0)
            blocks.append(b)
            return b
        cur = start()
        for it in self.items:
            if it[0] == 'label':
                if cur['items'] or cur['label'] or len(blocks) == 1:
                    cur = start(it[1])
                else:
                    cur['label'] = it[1]
                continue
            if cur is None:
                cur = start()
            cur['items'].append(it)
            if it[0] in ('if', 'goto', 'ret'):
                cur = start()
        # consecutive labels share a block only if empty blocks stay: they do (an empty block falls through)
        lab = {b['label']: b for b in blocks if b['label']}
        for i, b in enumerate(blocks):
            t = b['items'][-1] if b['items'] else None
            nxt = blocks[i + 1] if i + 1 < len(blocks) else None
            if t and t[0] == 'goto':
                if t[1] not in lab:
                    raise Bail('goto out')
                b['succ'] = [lab[t[1]]]
            elif t and t[0] == 'ret':
                b['succ'] = []
            elif t and t[0] == 'if' and t[5]:
                if t[5] not in lab:
                    raise Bail('goto out')
                b['succ'] = [lab[t[5]]] + ([nxt] if nxt else [])
            else:
                b['succ'] = [nxt] if nxt else []
        # what can't be reached goes (its phis would drag undefined values in)
        seen, st = set(), [blocks[0]]
        while st:
            b = st.pop()
            if b['id'] in seen:
                continue
            seen.add(b['id'])
            st += b['succ']
        self.blocks = [b for b in blocks if b['id'] in seen]
        for b in self.blocks:
            for s in b['succ']:
                s['preds'].append(b)
        self.done = set()
        self.incomplete = []
        self.stmts = []
        pos = 0
        self.undef = {}
        for b in self.blocks:
            b['start'] = pos
            pos += 1
            b['st'] = []
            lsb = {}
            last = None
            for it in b['items']:
                k = it[0]
                pos += 1
                v = None
                if k == 'g' and it[2] == 'pword':
                    v = Val('pword', b, pos, args=[self.read('p%d' % it[1], b)], reg=it[1])
                    self.write('g%d' % it[1], b, v)
                elif k == 'g':
                    v = Val('op', b, pos, op=it[2], args=[self.read('g%d' % r, b) for r in it[3]], regs=it[3], imm=it[4], raw=it[5], reg=it[1])
                    self.write('g%d' % it[1], b, v)
                elif k == 'lsr':
                    v = Val('load', b, pos, addr=self.expr(it[2], b), reg=it[1])
                    self.write('g%d' % it[1], b, v)
                elif k == 'ld':
                    v = Val('ctx', b, pos, reg=it[2])
                    self.write('g%d' % it[1], b, v)
                elif k == 'gx':
                    v = Val('gx', b, pos, expr=self.expr(it[2], b), reg=it[1])
                    self.write('g%d' % it[1], b, v)
                elif k == 'k':
                    lsb[it[1]] = v = Val('op', b, pos, op='lsb_mask', args=[self.read('g%d' % it[2], b)], regs=[it[2]], imm=[], raw=['F360_U(g%d)' % it[2]])
                elif k == 'gk':
                    if it[2] not in lsb:
                        raise Bail('lsb')
                    self.write('g%d' % it[1], b, lsb[it[2]])
                    last = None
                    continue
                elif k == 'vp':
                    v = Val('pref', b, pos, args=[self.read('g%d' % it[2], b)], reg=it[1])
                    self.write('p%d' % it[1], b, v)
                elif k == 'px':
                    v = Val('px', b, pos, expr=self.expr(it[2], b), reg=it[1])
                    if it[1] == 'tg':
                        b['tg'] = v
                    else:
                        self.write('p%d' % it[1], b, v)
                    b['st'].append(['px', pos, v])
                elif k == 'pctx':
                    g = self.read('g%d' % it[2], b)
                    v = Val('pctx', b, pos, reg=it[2], gv=g)
                    self.write('p%d' % it[1], b, v)
                elif k == 'lsp':
                    v = Val('pload', b, pos, addr=self.expr(it[2], b), reg=it[1])
                    if last is not None and last.kind == 'load' and last.reg == it[1]:
                        last.comp, v.gv = v, last
                    self.write('p%d' % it[1], b, v)
                elif k == 'p':
                    v = Val('p', b, pos, expr=self.expr(it[2], b), text=it[2], reg=it[1])
                    if last is not None and last.kind == 'op' and last.reg == it[1]:
                        last.comp, v.gv = v, last
                    self.write('p%d' % it[1], b, v)
                elif k == 'lsw':
                    b['st'].append(['lsw', pos, self.expr(it[1], b), self.read('g%d' % it[2], b)])
                elif k == 'lswc':
                    b['st'].append(['lswc', pos, self.expr(it[1], b), it[2]])
                elif k == 'st':
                    b['st'].append(['st', pos, it[1], self.read('g%d' % it[2], b)])
                elif k == 'opaque' or k == 'ret':
                    e = self.expr(it[1], b)
                    if '@TG@' in it[1]:
                        q = next(i for i, x in enumerate(e) if isinstance(x, str) and '@TG@' in x)
                        a, z = e[q].split('@TG@')
                        e[q:q + 1] = [a, ('p', 0, b['tg']), z]
                    b['st'].append(['raw', pos, e])
                elif k == 'goto':
                    b['st'].append(['goto', pos, it[1]])
                elif k == 'if':
                    b['st'].append(['if', pos, it[1], self.read('p%d' % it[2], b), it[3], [(n, self.read('g%d' % g, b)) for n, g in it[4]], it[5],
                                    self.expr(it[6], b) if it[6] else None])
                last = v
            b['end'] = pos
            pos += 1
            self.done.add(b['id'])
        for phi in self.incomplete:
            self.fill(phi)
        self.trivial()

    def expr(self, s, b):
        """text pieces with the values of the registers in it"""
        out, i = [], 0
        for m in TOK.finditer(s):
            out.append(s[i:m.start()])
            out.append((m[1], int(m[2]), self.read(m[0], b)))
            i = m.end()
        out.append(s[i:])
        return out

    def write(self, var, b, v):
        b['defs'][var] = v

    def read(self, var, b):
        if var in b['defs']:
            return b['defs'][var]
        if not b['preds']:
            if var not in self.undef:
                self.undef[var] = Val('undef', b, 0, reg=int(var[1:]))
            v = self.undef[var]
        elif len(b['preds']) == 1 and b['preds'][0]['id'] in self.done and b is not self.blocks[0]:
            v = self.read(var, b['preds'][0])
        else:
            v = Val('phi', b, b['start'], reg=int(var[1:]), var=var)
            b['phis'][var] = v
            b['defs'][var] = v
            if all(p['id'] in self.done for p in b['preds']):
                self.fill(v)
            else:
                self.incomplete.append(v)
            if var[0] == 'p':
                v.gv = self.read('g' + var[1:], b)
        b['defs'][var] = v
        return v

    def fill(self, phi):
        if phi.ops:
            return
        b = phi.block
        if b is self.blocks[0]:
            raise Bail('entry loop')
        phi.ops = [None]
        phi.ops = [self.read(phi.var, p) for p in b['preds']]

    def trivial(self):
        rep = {}

        def res(v):
            while v is not None and v.id in rep:
                v = rep[v.id]
            return v
        phis = [v for b in self.blocks for v in b['phis'].values()]
        ch = True
        while ch:
            ch = False
            for v in phis:
                if v.id in rep:
                    continue
                o = {res(x).id: res(x) for x in v.ops}
                o.pop(v.id, None)
                if len(o) == 1:
                    rep[v.id] = next(iter(o.values()))
                    ch = True
                elif len(o) == 0:
                    raise Bail('phi of nothing')
        self.res = res

        def fix(e):
            return [x if isinstance(x, str) else (x[0], x[1], res(x[2])) for x in e] if e else e
        vals, seen = [], set()

        def visit(v):
            if v.id in seen:
                return
            seen.add(v.id)
            vals.append(v)
            v.args = [res(a) for a in v.args] if v.args else v.args
            v.ops = [res(a) for a in v.ops]
            v.expr, v.addr = fix(v.expr), fix(v.addr)
            v.gv = res(v.gv)
        for b in self.blocks:
            for v in list(b['defs'].values()):
                visit(res(v))
            for s in b['st']:
                for i, x in enumerate(s):
                    if isinstance(x, Val):
                        s[i] = res(x)
                    elif isinstance(x, list) and x and s[0] in ('lsw', 'lswc', 'raw', 'if'):
                        if x and isinstance(x[0], tuple) and len(x[0]) == 2:
                            s[i] = [(n, res(g)) for n, g in x]
                        else:
                            s[i] = fix(x)
        # the values only reachable through others
        i = 0
        while True:
            todo = []
            for v in vals[i:]:
                todo += [a for a in (v.args or [])] + v.ops + [v.gv, v.comp]
                for e in (v.expr, v.addr):
                    todo += [x[2] for x in e or [] if not isinstance(x, str)]
            i = len(vals)
            for b in self.blocks:
                for s in b['st']:
                    for x in s:
                        if isinstance(x, Val):
                            todo.append(x)
                        elif isinstance(x, list):
                            todo += [y[-1] for y in x if isinstance(y, tuple)]
            for v in todo:
                if v is not None:
                    v = res(v)
                    visit(v)
            if len(vals) == i:
                break
        for v in vals:
            v.args = [res(a) for a in v.args] if v.args else v.args
            v.comp = v.comp if v.comp is None else res(v.comp)

    # ---- addresses as sums ----
    def lin(self, p, depth=0):
        """(atoms, constant) of a word value"""
        if depth > 40:
            return ((('P', p.id),), 0)
        if p.kind == 'p':
            t = p.text
            m = RE_LIT.match(t)
            if m:
                return ((), int(m[1], 0) & M32)
            m = RE_ILA.match(t)
            if m:
                return ((), int(m[1], 0) & 0x3FFFF)
            ps = [x[2] for x in p.expr if not isinstance(x, str)]
            sh = ''.join(x if isinstance(x, str) else '@' for x in p.expr)
            m = re.match(r'^\(@ \+ \(uint32_t\)\(int32_t\)\((-?(?:0x[0-9A-Fa-f]+|\d+))\)\)$', sh)
            if m:
                a = self.lin(ps[0], depth + 1)
                return (a[0], (a[1] + int(m[1], 0)) & M32)
            if sh == '(@ + @)':
                a, c = self.lin(ps[0], depth + 1), self.lin(ps[1], depth + 1)
                return (tuple(sorted(a[0] + c[0])), (a[1] + c[1]) & M32)
            if sh in ('(@ | (uint32_t)(int32_t)(0))', '@'):
                return self.lin(ps[0], depth + 1)
            return ((('P', p.id),), 0)
        if p.kind == 'pref':
            return self.lin0(p.args[0], depth + 1)
        if p.kind in ('pctx', 'phi') and p.gv is not None and p.gv.kind != 'undef':
            return self.lin0(p.gv, depth + 1)
        if p.kind == 'pload' and p.gv is not None:
            return ((('W', p.gv.id),), 0)
        return ((('P', p.id),), 0)

    def lin0(self, g, depth=0):
        if depth > 40:
            return ((('W', g.id),), 0)
        if g.kind == 'op':
            if g.comp is not None and g.comp.kind == 'p':
                return self.lin(g.comp, depth + 1)
            if g.op in ('ori',) and g.imm == [0]:
                return self.lin0(g.args[0], depth + 1)
        return ((('W', g.id),), 0)

    def alin(self, e):
        """an address expression 'pA + pB' or 'pA + const'"""
        at, c = (), 0
        s = ''.join(x if isinstance(x, str) else '@' for x in e)
        vs = [x[2] for x in e if not isinstance(x, str)]
        for t in s.split(' + '):
            t = t.strip()
            if t == '@':
                a = self.lin(vs.pop(0))
                at, c = at + a[0], c + a[1]
            elif num(t) is not None:
                c += num(t)
            else:
                return ((('E', id(e)),), 0)
        return (tuple(sorted(at)), c & M32)

    def sp(self, at):
        """atoms that are 16-byte aligned: the stack pointer, alone"""
        if not at:
            return True
        if len(at) != 1 or at[0][0] != 'W':
            return False
        return at[0][1] in self.sp_ids()

    def sp_ids(self):
        if not hasattr(self, '_sp'):
            self._sp = set()
            for b in self.blocks:
                for it in list(b['defs'].values()) + list(b['phis'].values()):
                    v = self.res(it)
                    if v.reg == 1 and v.kind in ('ctx', 'phi', 'undef'):
                        self._sp.add(v.id)
            if 'g1' in self.undef:
                self._sp.add(self.undef['g1'].id)
            for b in self.blocks:
                for x in b.get('ld1', []):
                    self._sp.add(x.id)
        return self._sp

    # ---- constants ----
    def const(self, v, depth=0):
        if hasattr(v, '_c'):
            return v._c
        v._c = None
        r = None
        if v.kind == 'load' and all(isinstance(x, str) for x in v.addr):
            r = self.image.quad(int(''.join(v.addr), 0))
            if r == (0, 0, 0, 0):                           # a variable rather than a constant
                r = None
            if r is not None:
                self.kused[int(''.join(v.addr), 0) & 0x3FFF0] = r
        elif v.kind == 'op' and depth < 30:
            o, im = v.op, v.imm
            a = [self.const(x, depth + 1) for x in v.args]
            if o == 'il':
                r = (im[0] & M32,) * 4
            elif o == 'ila':
                r = (im[0] & 0x3FFFF,) * 4
            elif o == 'ilhu':
                r = ((im[0] & 0xFFFF) << 16,) * 4
            elif o == 'ilh':
                r = ((im[0] & 0xFFFF) * 0x10001,) * 4
            elif o == 'fsmbi':
                w = []
                for k in range(4):
                    n = (im[0] >> (12 - 4 * k)) & 15
                    w.append(sum(0xFF << (24 - 8 * j) for j in range(4) if n >> (3 - j) & 1))
                r = tuple(w)
            elif a and all(x is not None for x in a):
                if o == 'iohl':
                    r = tuple(x | (im[0] & 0xFFFF) for x in a[0])
                elif o == 'ori':
                    r = tuple(x | (im[0] & M32) for x in a[0])
                elif o in ('ai',):
                    r = tuple((x + im[0]) & M32 for x in a[0])
                elif o == 'andi':
                    r = tuple(x & (im[0] & M32) for x in a[0])
                elif o == 'shlqbyi' and im[0] % 4 == 0:
                    r = tuple((a[0] + (0,) * 8)[k + (im[0] & 31) // 4] for k in range(4))
                elif o == 'rotqbyi' and im[0] % 4 == 0:
                    r = tuple(a[0][(k + im[0] // 4) & 3] for k in range(4))
                elif o in ('and', 'or', 'xor'):
                    r = tuple({'and': x & y, 'or': x | y, 'xor': x ^ y}[o] for x, y in zip(*a))
                elif o == 'nor':
                    r = tuple(~(x | y) & M32 for x, y in zip(*a))
        v._c = r
        return r

    def bits(self, v, depth=0):
        """the bits that a byte of v can have set, over all its bytes"""
        q = self.const(v)
        if q is not None:
            r = 0
            for w in q:
                r |= w | w >> 8 | w >> 16 | w >> 24
            return r & 255
        if v.kind == 'phi' and depth < 6:
            r = 0
            for x in v.ops:
                r |= self.bits(x, depth + 1) if x is not v else 0
            return r
        if v.kind != 'op' or depth > 12:
            return 255
        o, a = v.op, v.args
        if self.insert(v):
            return 31
        if o == 'andbi':
            return self.bits(a[0], depth + 1) & v.imm[0] & 255
        if o == 'and':
            return self.bits(a[0], depth + 1) & self.bits(a[1], depth + 1)
        if o in ('or', 'xor'):
            return self.bits(a[0], depth + 1) | self.bits(a[1], depth + 1)
        if o == 'selb':
            return self.bits(a[0], depth + 1) | self.bits(a[1], depth + 1)
        if o in ('rotqbyi', 'shlqbyi', 'rotqby', 'rotqmbyi', 'shlqby', 'rotqmby') or o == 'ori' and v.imm == [0]:
            return self.bits(a[0], depth + 1)
        if o == 'orbi':
            return self.bits(a[0], depth + 1) | v.imm[0] & 255
        return 255

    # ---- where a lane of a shuffle comes from ----
    def lane(self, v, k):
        """the value and lane that lane k of v copies, ('c', word), a run list for bytes, or None"""
        o = v.op
        if o == 'ori' and v.imm == [0]:
            return (v.args[0], k)
        if o == 'rotqbyi' and v.imm[0] % 4 == 0:
            return (v.args[0], (k + v.imm[0] // 4) & 3)
        if o == 'shlqbyi' and v.imm[0] % 4 == 0:
            n = k + (v.imm[0] & 31) // 4
            return (v.args[0], n) if n < 4 else ('c', 0)
        if o == 'rotqmbyi' and v.imm[0] % 4 == 0:
            n = k - ((-v.imm[0]) & 31) // 4
            return (v.args[0], n) if n >= 0 else ('c', 0)
        if o == 'selb':
            c = self.const(v.args[2])
            if c is not None and c[k] in (0, M32):
                return (v.args[1] if c[k] else v.args[0], k)
        if o in ('or', 'and', 'xor'):
            for a, b in ((0, 1), (1, 0)):
                c = self.const(v.args[a])
                if c is not None:
                    if c[k] == 0:
                        return ('c', 0) if o == 'and' else (v.args[b], k)
                    if c[k] == M32 and o == 'and':
                        return (v.args[b], k)
            if o in ('or', 'and') and v.args[0] is v.args[1]:
                return (v.args[0], k)
        if o == 'rotqby':
            a = self.lin0(v.args[1])
            if self.sp(a[0]) and a[1] % 4 == 0:
                return (v.args[0], (k + (a[1] & 15) // 4) & 3)
        if o == 'shufb':
            c = self.const(v.args[2])
            if c is not None:
                m = struct.pack('>4I', *c)[4 * k:4 * k + 4]
                if m[0] < 0x80 and m[0] % 4 == 0 and all(m[i] == m[0] + i for i in range(4)):
                    w = (m[0] & 31) >> 2
                    return (v.args[0], w) if w < 4 else (v.args[1], w - 4)
                if all(x >= 0x80 for x in m):
                    return ('c', sum((0 if x < 0xC0 else 0xFF if x < 0xE0 else 0x80) << (24 - 8 * i) for i, x in enumerate(m)))
                return ('b', m)
            ins = self.insert(v.args[2])
            if ins and self.sp(ins[1][0]):
                a = ins[1][1] & 15
                if ins[0] == 4:
                    return (v.args[0], 0) if a >> 2 == k else (v.args[1], k)
                if ins[0] == 8:
                    return (v.args[0], k & 1) if a >> 3 == k >> 1 else (v.args[1], k)
        return None

    def insert(self, m):
        """a cbd/chd/cwd/cdd control: (bytes, address sum, address text)"""
        if m.kind != 'op' or m.op not in ('cwd', 'cwx', 'chd', 'chx', 'cbd', 'cbx', 'cdd', 'cdx'):
            return None
        n = {'b': 1, 'h': 2, 'w': 4, 'd': 8}[m.op[1]]
        a = self.lin0(m.args[0])
        if m.op[2] == 'd':
            return (n, (a[0], (a[1] + m.imm[0]) & M32), m)
        c = self.lin0(m.args[1])
        return (n, (tuple(sorted(a[0] + c[0])), (a[1] + c[1]) & M32), m)

    def rot_load(self, v, k):
        """lane k of rotqby(load, amount): (load, byte offset from its address) where that is a constant"""
        if v.op != 'rotqby' or v.args[0].kind != 'load':
            return None
        s, a = self.lin0(v.args[1]), self.alin(v.args[0].addr)
        if s[0] != a[0]:
            return None
        return (v.args[0], (s[1] - a[1] + 4 * k) & 15)

    def part(self, v, k):
        """a byte or halfword of a loaded word, alone: (load, offset from its address, bytes, signed)"""
        if v.kind != 'op' or v.op not in ('andi', 'rotmi', 'xshw', 'rotmai'):
            return None
        a = v.args[0]
        if a.kind != 'op':
            return None
        rl = self.rot_load(a, k)
        if rl is None:
            return None
        d = rl[1]
        if v.op == 'andi' and v.imm[0] == 255:
            return (rl[0], (d + 3) & 15, 1, False)
        if v.op == 'andi' and v.imm[0] == 0xFFFF and d % 2 == 0:
            return (rl[0], (d + 2) & 15, 2, False)
        if v.op == 'xshw' and d % 2 == 0:
            return (rl[0], (d + 2) & 15, 2, True)
        if v.op in ('rotmi', 'rotmai'):
            n = -v.imm[0] & 63
            if n == 24:
                return (rl[0], d, 1, v.op == 'rotmai')
            if n == 16 and d % 2 == 0:
                return (rl[0], d, 2, v.op == 'rotmai')
        return None

    # ---- what a lane costs ----
    def depths(self):
        """how deep in loops each block is, from the branches that go back"""
        order = sorted(self.blocks, key=lambda b: b['start'])
        for b in order:
            b['depth'] = 0
        loops = {}
        for b in order:
            for s in b['succ']:
                if s['start'] <= b['start']:
                    loops[s['start']] = max(loops.get(s['start'], 0), b['start'])
        for lo, hi in loops.items():
            for b in order:
                if lo <= b['start'] <= hi:
                    b['depth'] += 1
        for b in order:
            b['w'] = 8 ** min(b['depth'], 5)

    @staticmethod
    def w(v):
        return v.block['w'] if v.block else 1

    def cost(self, v, t, k, vis=None):
        if (t, k) in v.reps:
            return 0
        return self.once((v.id, t, k), v, lambda: self.cost1(v, t, k))

    def cost1(self, v, t, k):
        r = min(self.scost(v, t, k, None), INF)
        if t != 'B':
            r = min(r, self.xcost(v))
        return r

    def xcost(self, v):
        """through the stack: once for all the lanes of a vector"""
        return (4 if ('S', 0) in v.reps else EXTRACT) * self.w(v) + (0 if v.V else self.vcost(v, set()))

    def once(self, mk, v, f):
        """f() kept for good. A value met again while it is being weighed (a loop's) counts nothing there; where such
        a value turns out not to be had as a scalar, what was weighed with it is weighed again."""
        if mk in self.memo:
            return self.memo[mk]
        if mk in self.opened:
            self.opened[mk] = True
            for d in self.deps:
                if d[0] != mk:
                    d[1].add(mk)
            return 0
        self.opened[mk] = False
        mine = (mk, set())
        self.deps.append(mine)
        r = f()
        self.deps.pop()
        hit = self.opened.pop(mk)
        self.memo[mk] = r
        mine[1].discard(mk)
        for d in mine[1]:
            self.users.setdefault(d, set()).add(mk)
        if hit and r >= EXTRACT * self.w(v):
            for u in self.users.pop(mk, ()):
                if u != mk and u not in self.opened:
                    self.memo.pop(u, None)
        return r

    def vcost(self, v, seen):
        if v.V or v.id in seen or len(seen) > 300:
            return 0
        seen.add(v.id)
        n = 4 * self.w(v)
        if v.kind == 'op':
            for a in v.args:
                n += self.vcost(a, seen)
        elif v.kind == 'phi':
            for a in v.ops:
                n += self.vcost(a, seen)
        return n

    @staticmethod
    def mix(cs):
        """operands together: they share work, so the dearest counts in full and the others for a quarter"""
        m = max(cs)
        return m + (sum(cs) - m) // 4

    def trunc(self, v):
        """a float made an integer and a float again (and a whole number added between): it never leaves the registers"""
        if v.op != 'csflt' or v.imm[0] != 155:
            return None
        a, n = v.args[0], 0
        for _ in range(4):
            if a.kind == 'op' and a.op == 'ai':
                n += a.imm[0]
                a = a.args[0]
            elif a.kind == 'op' and a.op == 'ori' and a.imm == [0]:
                a = a.args[0]
        if a.kind == 'op' and a.op == 'cflts' and abs(n) < 65536:
            return (a.args[0], 173 - a.imm[0], n)
        return None

    def scost(self, v, t, k, vis):
        c = lambda x, tt=t, kk=k: self.cost(x, tt, kk, vis)
        W = self.w(v)
        if v.kind in ('load', 'ctx'):
            return 3 * W if t != 'B' else INF
        if v.kind == 'undef':
            return 0 if t != 'B' else INF
        if v.kind == 'gx':
            return INF
        if v.kind == 'pword':
            return INF if t == 'B' else (0 if t == 'I' else INF) if k == 0 else 0
        if v.kind == 'phi':
            if t == 'B':
                return INF
            return W + self.mix([c(x) for x in v.ops])
        q = self.const(v)
        if q is not None:
            return (0 if q[k] in (0, M32) else INF) if t == 'B' else 1 if t == 'I' else W
        o = v.op
        l = self.lane(v, k)
        if l is not None:
            if l[0] == 'c':
                return 0 if t != 'B' or l[1] in (0, M32) else INF
            if l[0] == 'b':
                return sum(3 * W + self.cost(s, 'I', w, vis) for s, w, _, _, _ in self.runs(v, l[1]) if s is not None) if t == 'I' else INF
            return c(l[0], t, l[1])
        rl = self.rot_load(v, k)
        if rl is not None:
            if t == 'F':
                return 3 * W if rl[1] % 4 == 0 else INF
            if t == 'I':
                return (3 if rl[1] % 4 == 0 else 6 if rl[1] % 2 == 0 else 11) * W
        if t == 'B':
            if o in ('fcgt', 'fceq'):
                return 2 * W + self.mix([c(v.args[0], 'F'), c(v.args[1], 'F')])
            if o in ('fcmgt', 'fcmeq'):
                return 4 * W + self.mix([c(v.args[0], 'F'), c(v.args[1], 'F')])
            if o in ('ceq', 'cgt', 'clgt'):
                return 2 * W + self.mix([c(v.args[0], 'I'), c(v.args[1], 'I')])
            if o in ('ceqi', 'cgti', 'clgti'):
                return 2 * W + c(v.args[0], 'I')
            if o in ('and', 'or', 'nor', 'xor', 'andc', 'nand', 'orc', 'eqv'):
                return W + self.mix([c(v.args[0]), 0 if v.args[1] is v.args[0] else c(v.args[1])])
            if o == 'fsm':
                return 3 * W + c(v.args[0], 'I', 0)
            return INF
        if o == 'selb':
            b = c(v.args[2], 'B')
            r = 4 * W + self.mix([b, c(v.args[0]), c(v.args[1])])
            if t == 'I':
                r = min(r, 3 * W + self.mix([c(a) for a in v.args]))
            return r
        if o in ('and', 'andc') and t in 'FI':
            for i, j in ((0, 1), (1, 0)) if o == 'and' else ((0, 1),):
                b = c(v.args[j], 'B')
                if b < 30 * W:
                    return 3 * W + b + c(v.args[i])
        if t == 'F':
            if o in ('fa', 'fs', 'fm'):
                return 2 * W + self.mix([c(a) for a in v.args])
            if o in ('fma', 'fms', 'fnms'):
                return 2 * W + self.mix([c(a) for a in v.args])
            tr = self.trunc(v)
            if tr:
                return 6 * W + c(tr[0])
            if o in ('csflt', 'cuflt'):
                return 8 * W + c(v.args[0], 'I')
            if o == 'fi':
                e = v.args[1]
                if e.kind == 'op' and e.op in ('frest', 'frsqest') and e.args[0] is v.args[0]:
                    return (16 if e.op == 'frest' else 24) * W + c(v.args[0])
                return INF
            s = self.signop(v, k)
            if s:
                return 1 * W + c(s[1])
            return INF
        # integers
        if self.part(v, k):
            return 3 * W
        if k == 0 and v.comp is not None and v.comp.kind in ('p', 'pload'):
            return self.pcost(v.comp, vis)
        if o in CMP or o in ('fcgt', 'fceq', 'fcmgt', 'fcmeq'):
            return 3 * W + c(v, 'B')
        if o in WORDWISE and v.comp is not None:
            return 1 * W + self.mix([c(a) for a in v.args])
        if o in ('cflts', 'cfltu'):
            return (EXTRACT + 3) * W + c(v.args[0], 'F')
        if o in ('xshw', 'xsbh', 'ahi', 'ah', 'andbi', 'andhi', 'orbi', 'orhi', 'mpyi', 'mpyui', 'mpyu', 'mpy', 'sfh', 'sfhi') or o in WORDWISE:
            return 3 * W + self.mix([c(a) for a in v.args]) if self.own_int(o) else INF
        return INF

    def pcost(self, p, vis=None):
        """the word is computed anyway in most cases: its operands' lanes"""
        if ('P', 0) in p.reps:
            return 0
        return self.once((p.id, 'P', 0), p, lambda: self.pcost1(p))

    def pcost1(self, p):
        W = self.w(p)
        if p.kind in ('pload', 'pctx', 'undef', 'px'):
            return 2 * W
        if p.kind == 'pref':
            return self.cost(p.args[0], 'I', 0)
        if p.kind == 'phi':
            return W + self.mix([self.pcost(x) for x in p.ops])
        return min(INF, W + self.mix([0] + [self.pcost(x[2]) for x in p.expr if not isinstance(x, str)]))

    @staticmethod
    def own_int(o):
        return o in ('xshw', 'xsbh', 'ahi', 'ah', 'andbi', 'andhi', 'orbi', 'orhi', 'mpyi', 'mpyui', 'mpyu', 'mpy', 'sfh', 'sfhi', 'a', 'sf', 'ai', 'sfi',
                     'and', 'or', 'xor', 'nor', 'andc', 'orc', 'nand', 'eqv', 'andi', 'ori', 'xori')

    def signop(self, v, k):
        """|x| and -x by a constant mask"""
        if v.op in ('and', 'andc', 'xor'):
            for a, b in ((0, 1), (1, 0)):
                c = self.const(v.args[b])
                if c is None:
                    continue
                if v.op == 'and' and c[k] == 0x7FFFFFFF or v.op == 'andc' and b == 1 and c[k] == 0x80000000:
                    return ('F360_FABS(%s)', v.args[a])
                if v.op == 'xor' and c[k] == 0x80000000:
                    return ('(-%s)', v.args[a])
        return None

    def runs(self, v, m):
        """a word made of bytes m: (source, its word, bits to shift right (negative: left), mask, constant)"""
        out, i = [], 0
        while i < 4:
            if m[i] >= 0x80:
                c = (0 if m[i] < 0xC0 else 0xFF if m[i] < 0xE0 else 0x80) << (24 - 8 * i)
                out.append((None, 0, 0, 0, c))
                i += 1
                continue
            j = i
            while j + 1 < 4 and m[j + 1] < 0x80 and m[j + 1] == m[j] + 1 and m[j + 1] % 4:
                j += 1
            b = m[i] & 31
            s = v.args[0] if b < 16 else v.args[1]
            w = (b & 15) >> 2
            mask = sum(0xFF << (24 - 8 * q) for q in range(i, j + 1))
            out.append((s, w, 8 * (i - (b & 3)), mask, 0))
            i = j + 1
        return out

    # ---- code ----
    def put(self, v, key, typ, text, pos=None):
        n = '%s%d%s' % ({'I': 'i', 'F': 'f', 'P': 'q', 'V': 'v'}[key[0]], v.id, '' if not key[1] else 'xyz'[key[1] - 1])
        v.reps[key] = n
        self.names[n] = typ
        self.defs.setdefault(v.pos if pos is None else pos, []).append('%s = %s;' % (n, text))
        return n

    def phirep(self, v, key, typ):
        n = '%s%d%s' % ({'I': 'i', 'F': 'f', 'P': 'q', 'V': 'v'}[key[0]], v.id, '' if not key[1] else 'xyz'[key[1] - 1])
        v.reps[key] = n
        self.names[n] = typ
        self.edge.append((v, key))
        self.work.append((v, key))
        return n

    def text(self, e):
        return ''.join(x if isinstance(x, str) else (self.vec(x[2]) if x[0] == 'g' else self.word(x[2])) for x in e)

    def vec(self, v):
        key = ('V', 0)
        if key in v.reps:
            return v.reps[key]
        v.V = True
        if v.kind == 'phi':
            return self.phirep(v, key, 'f360_gt')
        if v.kind == 'load' and self.const(v) is not None:
            return self.put(v, key, 'f360_gt', 'F360_K(0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu)' % self.const(v))
        if v.kind == 'load':
            return self.put(v, key, 'f360_gt', 'F360_V(spu_ls_read128(ctx, %s))' % self.text(v.addr))
        if v.kind == 'ctx':
            return self.put(v, key, 'f360_gt', 'F360_LD(%d)' % v.reg)
        if v.kind == 'undef':
            n = v.reps[key] = 'v%d' % v.id
            self.names[n] = 'f360_gt'
            return n
        if v.kind == 'gx':
            return self.put(v, key, 'f360_gt', self.text(v.expr))
        if v.kind == 'pword':
            return self.put(v, key, 'f360_gt', 'F360_V(spu_pref_u32(%s))' % self.word(v.args[0]))
        if v.op == 'ori' and v.imm == [0]:
            n = v.reps[key] = self.vec(v.args[0])
            return n
        if v.op == 'rotqby' and not v.args[1].V and self.icheap(v.args[1]):
            return self.put(v, key, 'f360_gt', 'F360_ROTV(%s, %s)' % (self.vec(v.args[0]), self.int(v.args[1], 0)))
        ins = self.insert(v)
        if ins and all(self.icheap(x) for x in v.args):
            at = ' + '.join([self.int(x, 0) for x in v.args] + (['0x%Xu' % (v.imm[0] & M32)] if v.imm and v.imm[0] else []))
            return self.put(v, key, 'f360_gt', 'F360_CTL%d(%s)' % (ins[0], at))
        q = self.const(v)
        if q is not None and v.op != 'fsmbi':
            return self.put(v, key, 'f360_gt', 'F360_K(0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu)' % q)
        if v.op == 'shufb':
            c = self.const(v.args[2])
            if c is not None:
                m = struct.pack('>4I', *c)
                sp = [x >= 0x80 for x in m]
                two = [any(not t and (x >> 4 & 1) == z for x, t in zip(m, sp)) for z in (0, 1)]
                if v.args[0] is v.args[1]:
                    two = [True, False]
                if not any(sp) or not all(two):
                    if any(sp):                             # one source: the other operand holds 0x00, 0xFF and 0x80
                        m = bytes((16 if x < 0xC0 else 17 if x < 0xE0 else 18) if t else x & 15 for x, t in zip(m, sp))
                        k = 'F360_K(0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu)' % struct.unpack('>4I', m)
                        return self.put(v, key, 'f360_gt', 'F360_PERM(%s, F360_K(0xFF8000u, 0u, 0u, 0u), %s)' % (self.vec(v.args[1 if two[1] else 0]), k))
                    m = bytes(x & 31 for x in m)
                    k = 'F360_K(0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu)' % struct.unpack('>4I', m)
                    return self.put(v, key, 'f360_gt', 'F360_PERM(%s, %s, %s)' % (self.vec(v.args[0]), self.vec(v.args[1]), k))
            elif not self.bits(v.args[2]) & 128:
                return self.put(v, key, 'f360_gt', 'F360_PERM(%s, %s, %s)' % tuple(self.vec(x) for x in v.args))
        a = [self.vec(x) for x in v.args]
        i, out = 0, []
        for x in v.raw:
            if ARG.match(x):
                out.append('F360_U(%s)' % a[i])
                i += 1
            else:
                out.append(x)
        return self.put(v, key, 'f360_gt', 'F360_V(spu_%s(%s))' % (v.op, ', '.join(out)))

    def icheap(self, v):
        """its word is to be had without going through the stack"""
        return ('I', 0) in v.reps or self.const(v) is not None or self.scost(v, 'I', 0, None) <= EXTRACT * self.w(v)

    def word(self, p):
        key = ('P', 0)
        if key in p.reps:
            return p.reps[key]
        if p.kind == 'phi':
            return self.phirep(p, key, 'uint32_t')
        if p.kind == 'pref':
            n = p.reps[key] = self.int(p.args[0], 0)
            return n
        if p.kind == 'px':
            return self.put(p, key, 'uint32_t', self.text(p.expr))
        if p.kind == 'p' and p.gv is not None and p.gv.kind == 'op' and self.part(p.gv, 0):
            n = p.reps[key] = self.int(p.gv, 0)
            return n
        if p.kind == 'pload':
            if p.gv is not None:
                n = p.reps[key] = self.int(p.gv, 0)
                return n
            return self.put(p, key, 'uint32_t', 'f360_lwk(ls, %s, 0)' % self.text(p.addr))
        if p.kind == 'pctx':
            return self.put(p, key, 'uint32_t', 'spu_pref_ld(&ctx->gpr[%d])' % p.reg)
        if p.kind == 'undef':
            n = p.reps[key] = 'q%d' % p.id
            self.names[n] = 'uint32_t'
            return n
        return self.put(p, key, 'uint32_t', self.text(p.expr))

    def extract(self, v, t, k):
        """a lane of a vector through the stack"""
        self.stat['extract'] += 1
        n = self.vec(v)
        if ('S', 0) not in v.reps:
            v.reps[('S', 0)] = 's%d' % v.id
            self.names['s%d' % v.id] = 'slot'
            self.defs.setdefault(v.pos if v.kind != 'phi' else v.block['start'] + 0.5, []).append('F360_SLST(s%d, %s);' % (v.id, n))
        f = 'f360_slf' if t == 'F' else 'f360_slld'
        return self.put(v, (t, k), 'f360_ft' if t == 'F' else 'uint32_t', '%s(&s%d, %d)' % (f, v.id, k), v.pos if v.kind != 'phi' else v.block['start'] + 0.6)

    def int(self, v, k):
        key = ('I', k)
        if key in v.reps:
            return v.reps[key]
        q = self.const(v)
        if q is not None:
            return '0x%Xu' % q[k]
        if v.kind == 'undef':
            return '0u'
        if v.kind == 'pword':
            return self.word(v.args[0]) if k == 0 else '0u'
        if self.scost(v, 'I', k, None) > self.xcost(v):
            return self.extract(v, 'I', k)
        if v.kind == 'phi':
            return self.phirep(v, key, 'uint32_t')
        if v.kind == 'load':
            return self.put(v, key, 'uint32_t', 'f360_lwk(ls, %s, %d)' % (self.text(v.addr), k))
        if v.kind == 'ctx':
            return self.put(v, key, 'uint32_t', '((const uint32_t*)&ctx->gpr[%d])[%d]' % (v.reg, k))
        l = self.lane(v, k)
        if l is not None:
            if l[0] == 'c':
                return '0x%Xu' % l[1]
            if l[0] == 'b':
                t = []
                for s, w, sh, mask, c in self.runs(v, l[1]):
                    if s is None:
                        if c:
                            t.append('0x%Xu' % c)
                        continue
                    x = self.int(s, w)
                    t.append('((%s) & 0x%Xu)' % (x if sh == 0 else '%s >> %d' % (x, sh) if sh > 0 else '%s << %d' % (x, -sh), mask))
                return self.put(v, key, 'uint32_t', ' | '.join(t) or '0u')
            n = v.reps[key] = self.int(l[0], l[1])
            return n
        rl = self.rot_load(v, k)
        if rl is not None:
            ld, d = rl
            a = self.text(ld.addr)
            if d == 0:
                t = 'f360_lw(ls, %s)' % a
            else:
                t = 'f360_l%sr(ls, %s, (%s) + %du)' % ('w' if d % 4 == 0 else 'h' if d % 2 == 0 else 'b', a, a, d)
            return self.put(v, key, 'uint32_t', t, ld.pos)
        o = v.op
        pt = self.part(v, k)
        if pt:
            ld, d, n, sg = pt
            a = self.text(ld.addr)
            t = 'f360_l%s1(ls, %s)' % ('b' if n == 1 else 'h', a) if d == 0 else 'f360_l%s1r(ls, %s, (%s) + %du)' % ('b' if n == 1 else 'h', a, a, d)
            return self.put(v, key, 'uint32_t', t if not sg else '(uint32_t)(int32_t)(int%d_t)%s' % (8 * n, t), ld.pos)
        if k == 0 and v.comp is not None and v.comp.kind in ('p', 'pload'):
            n = v.reps[key] = self.word(v.comp)
            return n
        if o in CMP or o in ('fcgt', 'fceq', 'fcmgt', 'fcmeq', 'fsm'):
            return self.put(v, key, 'uint32_t', '(%s) ? 0xFFFFFFFFu : 0u' % self.cond(self.bool(v, k)))
        if o == 'selb':
            if self.cost(v.args[2], 'B', k) < 30 * self.w(v):
                b = self.bool(v.args[2], k)
                return self.put(v, key, 'uint32_t', '(%s) ? %s : %s' % (self.cond(b), self.int(v.args[1], k), self.int(v.args[0], k)))
            a, b, c = [self.int(x, k) for x in v.args]
            return self.put(v, key, 'uint32_t', '(%s & ~%s) | (%s & %s)' % (a, c, b, c))
        if o in ('and', 'andc'):
            for i, j in ((0, 1), (1, 0)) if o == 'and' else ((0, 1),):
                if self.cost(v.args[j], 'B', k) < 30 * self.w(v):
                    b, x = self.cond(self.bool(v.args[j], k)), self.int(v.args[i], k)
                    return self.put(v, key, 'uint32_t', '(%s) ? %s : %s' % ((b, x, '0u') if o == 'and' else (b, '0u', x)))
        if o in WORDWISE and v.comp is not None and v.comp.kind == 'p':
            m = {}
            for r, a in zip(v.regs, v.args):
                m[r] = self.int(a, k)
            t = ''.join(x if isinstance(x, str) else m[x[1]] for x in v.comp.expr)
            return self.put(v, key, 'uint32_t', t)
        if o in ('cflts', 'cfltu'):
            s = 173 - v.imm[0]
            x = self.flt(v.args[0], k)
            return self.put(v, key, 'uint32_t', 'f360_f2%s(%s%s)' % ('i' if o == 'cflts' else 'u', x, '' if s == 0 else ' * %s' % self.p2(s)))
        a = [self.int(x, k) for x in v.args]
        im = v.imm[0] if v.imm else 0
        t = {'xshw': '(uint32_t)(int32_t)(int16_t)%s', 'xsbh': '((uint32_t)(uint16_t)(int16_t)(int8_t)(%s >> 16) << 16) | (uint16_t)(int16_t)(int8_t)%s',
             'a': '%s + %s', 'and': '%s & %s', 'or': '%s | %s', 'xor': '%s ^ %s', 'nor': '~(%s | %s)', 'nand': '~(%s & %s)', 'andc': '%s & ~%s',
             'orc': '%s | ~%s', 'eqv': '~(%s ^ %s)', 'mpyu': '(%s & 0xFFFFu) * (%s & 0xFFFFu)',
             'mpy': '(uint32_t)((int32_t)(int16_t)%s * (int32_t)(int16_t)%s)',
             'ah': None, 'sfh': None}.get(o)
        if t:
            t = t % ((a[0], a[0]) if o == 'xsbh' else tuple(a))
        elif o == 'sf':
            t = '%s - %s' % (a[1], a[0])
        elif o == 'ai':
            t = '%s + 0x%Xu' % (a[0], im & M32)
        elif o == 'sfi':
            t = '0x%Xu - %s' % (im & M32, a[0])
        elif o in ('andi', 'ori', 'xori'):
            t = '%s %s 0x%Xu' % (a[0], {'andi': '&', 'ori': '|', 'xori': '^'}[o], im & M32)
        elif o in ('andbi', 'orbi'):
            t = '%s %s 0x%Xu' % (a[0], '&' if o == 'andbi' else '|', (im & 0xFF) * 0x01010101)
        elif o in ('andhi', 'orhi'):
            t = '%s %s 0x%Xu' % (a[0], '&' if o == 'andhi' else '|', (im & 0xFFFF) * 0x10001)
        elif o == 'mpyi':
            t = '(uint32_t)((int32_t)(int16_t)%s * %d)' % (a[0], im)
        elif o == 'mpyui':
            t = '(%s & 0xFFFFu) * 0x%Xu' % (a[0], im & 0xFFFF)
        elif o == 'ahi':
            t = '((%s + 0x%Xu) & 0xFFFF0000u) | ((%s + 0x%Xu) & 0xFFFFu)' % (a[0], (im & 0xFFFF) << 16, a[0], im & 0xFFFF)
        elif o == 'sfhi':
            t = '((0x%Xu - (%s & 0xFFFF0000u)) & 0xFFFF0000u) | ((0x%Xu - %s) & 0xFFFFu)' % ((im & 0xFFFF) << 16, a[0], im & 0xFFFF, a[0])
        elif o == 'ah':
            t = '(((%s & 0xFFFF0000u) + (%s & 0xFFFF0000u))) | ((%s + %s) & 0xFFFFu)' % (a[0], a[1], a[0], a[1])
        elif o == 'sfh':
            t = '(((%s & 0xFFFF0000u) - (%s & 0xFFFF0000u))) | ((%s - %s) & 0xFFFFu)' % (a[1], a[0], a[1], a[0])
        else:
            raise Bail('int ' + o)
        return self.put(v, key, 'uint32_t', t)

    @staticmethod
    def p2(s):
        return 'f360_c(0x%Xu)' % ((127 + s) << 23)

    def flt(self, v, k):
        key = ('F', k)
        if key in v.reps:
            return v.reps[key]
        q = self.const(v)
        if q is not None:
            return 'f360_c(0x%Xu)' % q[k]
        if v.kind == 'undef' or v.kind == 'pword' and k:
            return '0.0f'
        if self.scost(v, 'F', k, None) > self.xcost(v):
            return self.extract(v, 'F', k)
        if v.kind == 'phi':
            return self.phirep(v, key, 'f360_ft')
        if v.kind == 'load':
            return self.put(v, key, 'f360_ft', 'f360_lfk(ls, %s, %d)' % (self.text(v.addr), k))
        if v.kind == 'ctx':
            return self.put(v, key, 'f360_ft', '((const float*)&ctx->gpr[%d])[%d]' % (v.reg, k))
        l = self.lane(v, k)
        if l is not None:
            if l[0] == 'c':
                return 'f360_c(0x%Xu)' % l[1]
            if l[0] == 'b':
                raise Bail('float of bytes')
            n = v.reps[key] = self.flt(l[0], l[1])
            return n
        rl = self.rot_load(v, k)
        if rl is not None:
            ld, d = rl
            a = self.text(ld.addr)
            return self.put(v, key, 'f360_ft', 'f360_lf(ls, %s)' % a if d == 0 else 'f360_lfr(ls, %s, (%s) + %du)' % (a, a, d), ld.pos)
        o = v.op
        if o == 'selb':
            b = self.bool(v.args[2], k)
            return self.put(v, key, 'f360_ft', self.sel(b, self.flt(v.args[1], k), self.flt(v.args[0], k)))
        s = self.signop(v, k)
        if s:
            return self.put(v, key, 'f360_ft', s[0] % self.flt(s[1], k))
        if o in ('and', 'andc'):
            for i, j in ((0, 1), (1, 0)) if o == 'and' else ((0, 1),):
                if self.cost(v.args[j], 'B', k) < 30 * self.w(v):
                    b, x = self.bool(v.args[j], k), self.flt(v.args[i], k)
                    return self.put(v, key, 'f360_ft', self.sel(b, x, '0.0f') if o == 'and' else self.sel(b, '0.0f', x))
        tr = self.trunc(v)
        if tr:
            x = self.flt(tr[0], k)
            x = 'f360_trunc(%s%s)' % (x, '' if tr[1] == 0 else ' * %s' % self.p2(tr[1]))
            return self.put(v, key, 'f360_ft', x if tr[2] == 0 else '%s + %d.0f' % (x, tr[2]))
        if o in ('csflt', 'cuflt'):
            s = v.imm[0] - 155
            x = 'f360_%s2f(%s)' % ('i' if o == 'csflt' else 'u', self.int(v.args[0], k))
            return self.put(v, key, 'f360_ft', x if s == 0 else '%s * %s' % (x, self.p2(s)))
        if o == 'fi':
            return self.put(v, key, 'f360_ft', 'f360_%s(%s)' % ('rcp' if v.args[1].op == 'frest' else 'rsq', self.flt(v.args[0], k)))
        a = [self.flt(x, k) for x in v.args]
        t = {'fa': '%s + %s', 'fs': '%s - %s', 'fm': '%s * %s', 'fma': 'F360_FMA(%s, %s, %s)', 'fms': 'F360_FMA(%s, %s, -%s)',
             'fnms': '-F360_FMA(%s, %s, -%s)'}[o]
        return self.put(v, key, 'f360_ft', t % tuple(a))

    # conditions: ('fgt', a, b), ('feq', a, b), ('i', text), ('c', 0/1), ('not', x), ('and', x, y), ('or', x, y)
    def bool(self, v, k):
        q = self.const(v)
        if q is not None:
            return ('c', q[k] != 0)
        l = self.lane(v, k)
        if l is not None:
            return ('c', l[1] != 0) if l[0] == 'c' else self.bool(l[0], l[1])
        o = v.op
        if o in ('fcgt', 'fceq'):
            return ('fgt' if o == 'fcgt' else 'feq', self.flt(v.args[0], k), self.flt(v.args[1], k))
        if o in ('fcmgt', 'fcmeq'):
            return ('fgt' if o == 'fcmgt' else 'feq', 'F360_FABS(%s)' % self.flt(v.args[0], k), 'F360_FABS(%s)' % self.flt(v.args[1], k))
        if o in CMP:
            a = self.int(v.args[0], k)
            b = self.int(v.args[1], k) if len(v.args) > 1 else None
            if b is None:
                im = v.imm[0]
                b = '0x%Xu' % (im & M32)
            if o[:3] == 'ceq':
                return ('i', '%s == %s' % (a, b))
            if o[:3] == 'cgt':
                return ('i', '(int32_t)%s > (int32_t)%s' % (a, b))
            return ('i', '%s > %s' % (a, b))
        if o == 'fsm':
            return ('i', '((%s >> %d) & 1u) != 0u' % (self.int(v.args[0], 0), 3 - k))
        a = self.bool(v.args[0], k)
        b = a if v.args[1] is v.args[0] else self.bool(v.args[1], k)
        if o == 'and':
            return a if a == b else ('and', a, b)
        if o == 'or':
            return a if a == b else ('or', a, b)
        if o == 'nor':
            return ('not', a if a == b else ('or', a, b))
        if o == 'nand':
            return ('not', a if a == b else ('and', a, b))
        if o == 'andc':
            return ('and', a, ('not', b))
        if o == 'orc':
            return ('or', a, ('not', b))
        x = ('i', '(%s) != (%s)' % (self.cond(a), self.cond(b)))
        return x if o == 'xor' else ('not', x)

    def cond(self, b):
        t = b[0]
        if t == 'fgt':
            return '%s > %s' % b[1:]
        if t == 'feq':
            return '%s == %s' % b[1:]
        if t == 'i':
            return b[1]
        if t == 'c':
            return '1' if b[1] else '0'
        if t == 'not':
            return '!(%s)' % self.cond(b[1])
        return '(%s) %s (%s)' % (self.cond(b[1]), '&' if t == 'and' else '|', self.cond(b[2]))

    def sel(self, b, x, y):
        """b ? x : y for floats: nested, so that each compare can be an fsel"""
        t = b[0]
        if t == 'c':
            return x if b[1] else y
        if t == 'not':
            return self.sel(b[1], y, x)
        if t == 'and':
            return '(%s)' % self.sel(b[1], '(%s)' % self.sel(b[2], x, y), y)
        if t == 'or':
            return '(%s)' % self.sel(b[1], x, '(%s)' % self.sel(b[2], x, y))
        if t == 'fgt':
            return 'f360_gsel(%s, %s, %s, %s)' % (b[1], b[2], x, y)
        return '(%s) ? %s : %s' % (self.cond(b), x, y)

    # ---- stores ----
    def store(self, pos, addr, v):
        a = self.alin(addr)
        chain, x = [], v
        while x.kind == 'op' and x.op == 'shufb' and not x.V:
            ins = self.insert(x.args[2])
            if ins is None:
                break
            chain.append((ins, x.args[0]))
            x = x.args[1]
        ok = chain and x.kind == 'load' and x.block is not None and self.alin(x.addr) == a and len(chain) <= 4
        out = []
        if ok:
            # the same quadword read, inserted into and written back
            for ins, src in chain[::-1]:
                n, m, mv = ins
                same = m[0] == a[0] and (m[1] - a[1]) % 16 == 0
                d = (m[1] - a[1]) & 15 if m[0] == a[0] else None
                if d is None:
                    r = '(%s)' % ' + '.join([self.int(y, 0) for y in mv.args] + (['0x%Xu' % (mv.imm[0] & M32)] if mv.imm else []))
                at = self.text(addr)
                if n == 4 or n == 8:
                    for w in range(n // 4):
                        f, i = self.cost(src, 'F', w), self.cost(src, 'I', w)
                        t = 'f' if f < i else 'w'
                        val = self.flt(src, w) if f < i else self.int(src, w)
                        if same and n == 4:
                            out.append('f360_s%s(ls, %s, %s);' % (t, at, val))
                        else:
                            rr = '(%s) + %du' % (at, d) if d is not None else r
                            if n == 8:
                                rr = '((%s) & 8u) + %du' % (rr, 4 * w)
                            out.append('f360_s%sr(ls, %s, %s, %s);' % (t, at, rr, val))
                else:
                    val = self.int(src, 0)
                    if same:
                        out.append('f360_s%s(ls, %s, %s);' % ('h' if n == 2 else 'b', at, val))
                    else:
                        rr = '(%s) + %du' % (at, d) if d is not None else r
                        out.append('f360_s%s(ls, ((%s) & 0x3FFF0u) | ((%s) & 15u), %s);' % ('h' if n == 2 else 'b', at, rr, val))
            self.stat['stores'] += 1
            return out
        # a vector put together from single words, wanted by nothing but this store
        if chain and not v.V:
            c = 0
            W = self.w(v)
            pick = []
            for k in range(4):
                f, i = self.cost(v, 'F', k), self.cost(v, 'I', k)
                c += min(f, i) + 2 * W
                pick.append('F' if f <= i else 'I')
            if c <= self.vcost(v, set()) + 6 * W and c < EXTRACT * W:
                at = self.text(addr)
                for k in range(4):
                    val = self.flt(v, k) if pick[k] == 'F' else self.int(v, k)
                    out.append('f360_s%sk(ls, %s, %d, %s);' % ('f' if pick[k] == 'F' else 'w', at, k, val))
                self.stat['splits'] += 1
                return out
        return ['spu_ls_write128(ctx, %s, F360_U(%s));' % (self.text(addr), self.vec(v))]

    def test(self, half, p, eq):
        """the condition of a branch: true when p != 0 (its low half)"""
        neg = eq == '=='
        x = p
        while x.kind == 'p' and ''.join(y if isinstance(y, str) else '@' for y in x.expr) == '@':
            x = x.expr[1][2] if not isinstance(x.expr[1], str) else x
        g = x.args[0] if x.kind == 'pref' else x.gv if x.kind == 'p' and x.gv is not None and x.gv.kind == 'op' else None
        if g is not None:
            if self.cost(g, 'B', 0) < 60 * self.w(g):
                b = self.bool(g, 0)
                return '!(%s)' % self.cond(b) if neg else self.cond(b)
            if x.kind == 'pref' and ('I', 0) not in g.reps and self.scost(g, 'I', 0, None) > 20 * self.w(g):
                s, k = g, 0
                for _ in range(8):
                    l = self.lane(s, k) if s.kind == 'op' else None
                    if l is None or l[0] in ('c', 'b'):
                        break
                    s, k = l
                return '%sF360_VNZ%s(%s, %d)' % ('!' if neg else '', 'H' if half else '', self.vec(s), k)
        w = self.word(p)
        return '%s%s %s 0' % ('(uint16_t)' if half else '', w, eq)

    def generate(self):
        body = {}
        # the vectors that are wanted whole come first: a lane of one is then cheap to weigh
        for b in self.blocks:
            for s in b['st']:
                if s[0] == 'st':
                    self.vec(s[3])
                elif s[0] == 'raw':
                    self.text(s[2])
                elif s[0] == 'px':                          # reading a channel does something: it stays, wanted or not
                    self.word(s[2])
        for b in self.blocks:
            for s in b['st']:
                if s[0] == 'lsw' and not (s[3].kind == 'op' and s[3].op == 'shufb' and self.insert(s[3].args[2])):
                    self.vec(s[3])
        for b in self.blocks:
            for s in b['st']:
                k, pos = s[0], s[1]
                if k == 'lsw':
                    body[pos] = self.store(pos, s[2], s[3])
                elif k == 'lswc':
                    body[pos] = ['spu_ls_write128(ctx, %s, ctx->gpr[%d]);' % (self.text(s[2]), s[3])]
                elif k == 'st':
                    body[pos] = ['F360_ST(%d, %s);' % (s[2], self.vec(s[3]))]
                elif k == 'raw':
                    body[pos] = [self.text(s[2])]
                elif k == 'if':
                    c = self.test(s[2], s[3], s[4])
                    st = ''.join('F360_ST(%d, %s); ' % (n, self.vec(g)) for n, g in s[5])
                    if s[6]:
                        body[pos] = ('if', c, st, s[6])
                    else:
                        body[pos] = ['if (%s) %s' % (c, self.text(s[7]))]
        while self.work:
            v, key = self.work.pop()
            for x in v.ops:
                self.rep(x, key)
        # out
        lab = {b['label']: b for b in self.blocks if b['label']}
        phis = {}
        for v, key in self.edge:
            phis.setdefault(v.block['id'], []).append((v, key))

        def copies(b, s):
            cp = []
            i = s['preds'].index(b)
            for v, key in phis.get(s['id'], []):
                src = self.rep(v.ops[i], key)
                if src != v.reps[key]:
                    cp.append((v.reps[key], src, self.names[v.reps[key]]))
            ds = {c[0] for c in cp}
            if any(re.search(r'\b%s\b' % d, c[1]) for c in cp for d in ds if d != c[0]):
                return '{ ' + ''.join('const %s t%d = %s; ' % (t, j, y) for j, (x, y, t) in enumerate(cp)) + \
                    ''.join('%s = t%d; ' % (x, j) for j, (x, y, t) in enumerate(cp)) + '}'
            return ' '.join('%s = %s;' % (x, y) for x, y, t in cp)
        used = {b['id']: b for b in self.blocks}
        order = sorted(self.blocks, key=lambda b: b['start'])
        text = {}
        for i, b in enumerate(order):
            out = []
            ps = sorted(p for p in set(self.defs) | set(body) if b['start'] <= p < b['end'] + 0.9 and (p > b['start'] or p == b['start']))
            nxt = order[i + 1] if i + 1 < len(order) else None
            term = False
            tail = []
            for p in ps:
                out += self.defs.get(p, [])
                x = body.get(p)
                if isinstance(x, tuple):
                    t = lab[x[3]]
                    c = copies(b, t)
                    out.append('if (%s) { %s%s goto %s; }' % (x[1], x[2], c, x[3]))
                elif x:
                    out += x
            last = b['st'][-1] if b['st'] else None
            if last and last[0] == 'goto':
                c = copies(b, lab[last[2]])
                if c:
                    out.append(c)
                out.append('goto %s;' % last[2])
            elif b['succ'] and not (last and last[0] == 'raw' and last[2] and str(last[2][0]).startswith('SPU_RET_V')):
                s = b['succ'][-1]
                c = copies(b, s)
                if c:
                    out.append(c)
                if nxt is not s:
                    if not s['label']:
                        s['label'] = 'loc_b%d' % s['id']
                    out.append('goto %s;' % s['label'])
            text[b['id']] = out
        # copies() may have asked for more (a constant's name): nothing new may be pending
        if self.work:
            raise Bail('late')
        head = []
        ty = {}
        for n, t in self.names.items():
            ty.setdefault(t, []).append(n)
        for t, ns in sorted(ty.items()):
            head.append('    %s %s;' % ('f360_gt' if t == 'slot' else t, ', '.join(sorted(ns))))
        head.append('    uint8_t* ls = (uint8_t*)ctx->ls_vec; F360_KEEP(ls);')
        for a, q in sorted(self.kused.items()):
            head.append('    F360_KCHK(0x%X, 0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu);' % ((a,) + q))
        res = []
        for b in order:
            if b['label']:
                res.append('%s: ;' % b['label'])
            res += ['        ' + x for x in text[b['id']]]
        return head + res

    def rep(self, v, key):
        t, k = key
        if t == 'V':
            return self.vec(v)
        if t == 'P':
            return self.word(v)
        return self.int(v, k) if t == 'I' else self.flt(v, k)


RE_LBL = re.compile(r'^(loc_\w+):$')
RE_CALL = re.compile(r'ctx->host_depth\+\+; (\w+)\(ctx\);')
RE_TAIL = re.compile(r'SPU_DIRECT\(ctx, [^,]+, (\w+)\)')
RE_R3 = re.compile(r'F360_LD\(3\)|ctx->gpr\[3\]')


def results(fns, src, image):
    """drops the stores of r3 (a function's result) that no caller reads: fns is name -> its lines, changed in place"""
    ev = {}                                                 # name -> [(events, successors)], events from last to first
    data = set()
    for va, b in image.seg:
        data |= set(struct.unpack('>%dI' % (len(b) // 4), b[:len(b) & ~3]))
    taken = {int(x, 0) & 0x3FFFF for x in re.findall(r'spu_ila?\((0x[0-9A-Fa-f]+|\d+)\)', src)} | data
    for n, ls in fns.items():
        at = {RE_LBL.match(l.strip())[1]: i for i, l in enumerate(ls) if RE_LBL.match(l.strip())}
        out = []
        for i, l in enumerate(ls):
            t = l.strip()
            if RE_CHK.match(t) or t.startswith('SPU_PREF_CHK('):
                out.append(([], [i + 1]))
                continue
            e, m = [], RE_CALL.search(t)
            if m:
                a, z = t[:m.start()], t[m.end():]
                e += ['use'] if RE_R3.search(z) else []
                e.append(('call', m[1]))
                e += ['use'] if re.search(r'ctx->gpr\[3\]', a) else []
                e += ['def'] if 'F360_ST(3,' in a else []
                out.append((e, [i + 1]))
                continue
            nx = [i + 1]
            j = [at[x] for x in re.findall(r'goto (loc_\w+);', t)]
            c = t.startswith('if (')
            if j:
                nx = j + (nx if c else [])
            m = RE_TAIL.search(t)
            if m:
                e.append(('tail', m[1]))
                nx = nx if c else []
            elif 'SPU_RET_V(' in t:
                e.append('ret')
                nx = nx if c else []
            elif 'spu_halt(ctx)' in t or 'spu_stop(ctx)' in t:
                nx = nx if c else []
            elif 'return;' in t or 'spu_indirect' in t or 'g_spu_trampoline_fn' in t:
                e.append('use')
            if RE_R3.search(t):
                e.append('use')
            if 'F360_ST(3,' in t:
                e.append('def?' if c else 'def')
            out.append((e, nx))
        ev[n] = out
    livein, ret = dict.fromkeys(fns, False), {}
    called = {x[1] for o in ev.values() for e, _ in o for x in e if isinstance(x, tuple)}
    for n in fns:
        a = n.split('_')[-1]
        a = int(a, 16) if re.match(r'^[0-9A-F]{8}$', a) else 0
        ret[n] = n not in called or a in taken
    live = {n: [False] * (len(o) + 1) for n, o in ev.items()}
    ch = True
    while ch:
        ch = False
        for n, o in ev.items():
            lv = live[n]
            again = True
            while again:
                again = False
                for i in range(len(o) - 1, -1, -1):
                    e, nx = o[i]
                    v = any(lv[x] for x in nx)
                    for x in e:
                        if x == 'use':
                            v = True
                        elif x == 'def':
                            v = False
                        elif x == 'ret':
                            v = v or ret[n]
                        elif x[0] == 'call':
                            if v and not ret.get(x[1], True):
                                ret[x[1]] = ch = True
                            v = livein.get(x[1], True)      # r3 is the callee's to lose
                        elif x[0] == 'tail':
                            if ret[n] and not ret.get(x[1], True):
                                ret[x[1]] = ch = True
                            v = v or livein.get(x[1], True)
                    if v and not lv[i]:
                        lv[i] = again = ch = True
            if lv and lv[0] and not livein[n]:
                livein[n] = ch = True
    drop = 0
    for n, ls in fns.items():
        for i, l in enumerate(ls):
            if 'F360_ST(3,' not in l:
                continue
            e, nx = ev[n][i]
            v = any(live[n][x] for x in nx)
            for x in e:                                     # what comes after the store on its line
                if x in ('def', 'def?'):
                    break
                v = v or x == 'use' or x == 'ret' and ret[n] or isinstance(x, tuple) and livein.get(x[1], True)
            if not v:
                ls[i] = re.sub(r'F360_ST\(3, g\d+\); ?', '', l)
                drop += 1
    return drop


def run(src, elf=None, only=None, skip=()):
    lines = src.split('\n')
    image = Image(elf, src)
    out, i, helped = [], 0, False
    stat = dict(functions=0, kept=0, extract=0, stores=0, splits=0)
    why = {}
    fns = {}
    for q, l in enumerate(lines):
        m = RE_FN.match(l)
        if m:
            e = q
            while lines[e] != '}':
                e += 1
            fns[m[1]] = lines[q + 1:e]
    stat['r3'] = results(fns, src, image)
    while i < len(lines):
        m = RE_FN.match(lines[i])
        if m:
            j = i
            while lines[j] != '}':
                j += 1
            fn = m[1].split('_')[-1]
            body = fns[m[1]]
            prom = any(l.lstrip().startswith('f360_gt g') for l in body[:4])
            if prom and helped and (not only or fn in only) and fn not in skip:
                try:
                    Val.n = 0
                    f = Func(m[1], body, image, stat)
                    f_out = f.generate()
                    out += [lines[i]] + f_out + ['}']
                    stat['functions'] += 1
                    i = j + 1
                    continue
                except (Bail, RecursionError) as e:
                    why[str(e)[:60]] = why.get(str(e)[:60], 0) + 1
                    stat['kept'] += 1
            out += lines[i:j + 1]
            i = j + 1
            continue
        out.append(lines[i])
        if not helped and lines[i].startswith('static inline uint32_t f360_vpref'):
            out.append(HELP)
            helped = True
        i += 1
    return '\n'.join(out), stat, why


if __name__ == '__main__':
    sys.setrecursionlimit(20000)
    a = sys.argv[1:]

    def opt(n):
        if n in a:
            k = a.index(n)
            v = a[k + 1]
            del a[k:k + 2]
            return v
        return None
    elf, only, skip = opt('--elf'), opt('--only'), opt('--skip')
    src = open(a[0], encoding='utf-8', newline='').read().replace('\r\n', '\n')
    text, st, why = run(src, elf, only.split(',') if only else None, skip.split(',') if skip else ())
    open(a[1], 'w', encoding='utf-8', newline='').write(text)
    print('%s: %s %s' % (a[0].replace('\\', '/').split('/')[-2], ' '.join('%s %d' % x for x in st.items()), why or ''))
