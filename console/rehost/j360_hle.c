/* journey360: firmware the game needs that ps3recomp doesn't provide.
 *
 * - sysPrxForUser's module loader. Journey loads two PRX modules of its own from USRDIR/Data/Prx (elfUAGold,
 *   HotLoadUAGold). rh_load already placed and patched both (rehost.c), so loading one finds it by name and
 *   starting one runs its own module_start.
 * - The modules' imports: 56 functions of the firmware's sys_libc, sys_libm and sys_libstdcxx (names from their
 *   NIDs). ps3recomp has none of these libraries; the EBOOT links its own C library statically.
 * - Small stubs for imports ps3recomp lacks (cellRec, _sys_spu_printf_*, cellVideoOutGetScreenSize).
 *
 * Guest memory is identity-mapped (rehost.h), so guest pointers are host pointers here. */
#include "ppu_recomp.h"
#include "rehost.h"

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*));
extern uint64_t ppu_guest_call(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4,
                               uint64_t a5, uint64_t a6, uint64_t a7);
extern void* _sys_memalign(uint32_t align, uint32_t size);   /* ps3recomp sysPrxForUser.c: the guest heap */
extern int32_t _sys_free(void* ptr);

#define G(a) ((void*)(uintptr_t)(uint32_t)(a))
static void ret(ppu_context* c, uint64_t v) { c->gpr[3] = v; }
static void ret_s32(ppu_context* c, int32_t v) { c->gpr[3] = (uint64_t)(int64_t)v; }

/* ---- the PRX loader ------------------------------------------------------------------------------------------ */
enum { PRX_ID_BASE = 0x23000100u };
#define CELL_PRX_ERROR_UNKNOWN_MODULE 0x8001112Eu
#define CELL_PRX_ERROR_ALREADY_STARTED 0x80011133u
#define CELL_PRX_ERROR_NOT_STARTED 0x80011134u

static rh_module* mod_by_id(uint32_t id)
{
    const uint32_t i = id - PRX_ID_BASE;
    return i < g_rh_nmod ? &g_rh_mod[i] : NULL;
}

/* sys_prx_load_module(path, flags, opt): the module whose file name the path ends in. */
static void hle_prx_load_module(ppu_context* c)
{
    const char* path = (const char*)G(c->gpr[3]);
    const char* base = path ? path : "";
    for (const char* p = base; *p; p++) if (*p == '/') base = p + 1;
    for (unsigned i = 0; i < g_rh_nmod; i++) {
        const size_t n = strlen(g_rh_mod[i].name);
        if (!strncmp(base, g_rh_mod[i].name, n) && base[n] == '.') {
            g_rh_mod[i].loaded = 1;
            fprintf(stderr, "[j360] sys_prx_load_module %s -> 0x%08X\n", path, PRX_ID_BASE + i);
            ret(c, PRX_ID_BASE + i);
            return;
        }
    }
    fprintf(stderr, "[j360] sys_prx_load_module %s: no such module\n", path ? path : "(null)");
    ret_s32(c, (int32_t)CELL_PRX_ERROR_UNKNOWN_MODULE);
}

/* sys_prx_start_module(id, args, argp, modres, flags, opt): module_start(args, argp), its result into *modres. */
static void hle_prx_start_module(ppu_context* c)
{
    rh_module* m = mod_by_id((uint32_t)c->gpr[3]);
    if (!m) { ret_s32(c, (int32_t)CELL_PRX_ERROR_UNKNOWN_MODULE); return; }
    if (m->started) { ret_s32(c, (int32_t)CELL_PRX_ERROR_ALREADY_STARTED); return; }
    const uint64_t args = c->gpr[4], argp = c->gpr[5];
    const uint32_t modres = (uint32_t)c->gpr[6];
    int32_t r = 0;
    m->started = 1;
    if (m->start_opd) r = (int32_t)ppu_guest_call(m->start_opd, args, argp, 0, 0, 0, 0, 0, 0);
    fprintf(stderr, "[j360] %s: module_start -> %d\n", m->name, (int)r);
    if (modres) vm_write32(modres, (uint32_t)r);
    ret(c, 0);
}

static void hle_prx_stop_module(ppu_context* c)
{
    rh_module* m = mod_by_id((uint32_t)c->gpr[3]);
    if (!m) { ret_s32(c, (int32_t)CELL_PRX_ERROR_UNKNOWN_MODULE); return; }
    if (!m->started) { ret_s32(c, (int32_t)CELL_PRX_ERROR_NOT_STARTED); return; }
    const uint32_t modres = (uint32_t)c->gpr[6];
    int32_t r = 0;
    if (m->stop_opd) r = (int32_t)ppu_guest_call(m->stop_opd, c->gpr[4], c->gpr[5], 0, 0, 0, 0, 0, 0);
    m->started = 0;
    fprintf(stderr, "[j360] %s: module_stop -> %d\n", m->name, (int)r);
    if (modres) vm_write32(modres, (uint32_t)r);
    ret(c, 0);
}

/* Unloading keeps the image where it is: a later load finds it again (its data as the module left it, which a fresh
 * load wouldn't; the game loads each once). */
static void hle_prx_unload_module(ppu_context* c)
{
    rh_module* m = mod_by_id((uint32_t)c->gpr[3]);
    if (m) m->loaded = 0;
    ret_s32(c, m ? 0 : (int32_t)CELL_PRX_ERROR_UNKNOWN_MODULE);
}

static void hle_ok(ppu_context* c) { ret(c, 0); }

/* ---- printf for guest arguments ---------------------------------------------------------------------------------
 * The ELF64 ABI passes a variadic call's arguments in 8-byte slots, r3-r10 then the caller's parameter save area
 * (sp + 48 + 8 * slot); doubles go in the slot too (as well as in an FPR). The PS3 is ILP32: int, long and pointers
 * are the slot's low word, long long its whole. */
typedef struct { ppu_context* c; unsigned slot; } va_guest;

static uint64_t va_next(va_guest* v)
{
    const unsigned s = v->slot++;
    if (s < 8) return v->c->gpr[3 + s];
    return vm_read64((uint32_t)v->c->gpr[1] + 48u + 8u * s);
}

static int j360_vformat(char* out, size_t cap, const char* fmt, va_guest* va)
{
    size_t n = 0;
#define PUT(ch) do { if (n + 1 < cap) out[n] = (ch); n++; } while (0)
    for (const char* f = fmt; *f; f++) {
        if (*f != '%') { PUT(*f); continue; }
        char spec[32];
        size_t k = 0;
        spec[k++] = '%';
        f++;
        while (*f && strchr("-+ #0", *f) && k < 8) spec[k++] = *f++;
        if (*f == '*') { k += (size_t)snprintf(spec + k, sizeof spec - k, "%d", (int)(int32_t)va_next(va)); f++; }
        else while (*f >= '0' && *f <= '9' && k < 16) spec[k++] = *f++;
        if (*f == '.') {
            spec[k++] = *f++;
            if (*f == '*') { k += (size_t)snprintf(spec + k, sizeof spec - k, "%d", (int)(int32_t)va_next(va)); f++; }
            else while (*f >= '0' && *f <= '9' && k < 24) spec[k++] = *f++;
        }
        int lng = 0;   /* 2 = 64-bit */
        for (;; f++) {
            if (*f == 'h') continue;
            if (*f == 'l') { if (f[1] == 'l') { lng = 2; f++; } continue; }
            if (*f == 'q' || *f == 'j' || *f == 'L') { lng = 2; continue; }
            if (*f == 'z' || *f == 't') continue;
            break;
        }
        const char conv = *f;
        if (!conv) break;
        char tmp[512];
        int w = 0;
        switch (conv) {
        case 'd': case 'i': {
            const uint64_t a = va_next(va);
            const long long v = lng == 2 ? (long long)a : (long long)(int32_t)a;
            spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = conv; spec[k] = 0;
            w = snprintf(tmp, sizeof tmp, spec, v);
            break; }
        case 'u': case 'x': case 'X': case 'o': {
            const uint64_t a = va_next(va);
            const unsigned long long v = lng == 2 ? a : (uint32_t)a;
            spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = conv; spec[k] = 0;
            w = snprintf(tmp, sizeof tmp, spec, v);
            break; }
        case 'p': {
            w = snprintf(tmp, sizeof tmp, "0x%08x", (uint32_t)va_next(va));
            break; }
        case 'c': {
            spec[k++] = 'c'; spec[k] = 0;
            w = snprintf(tmp, sizeof tmp, spec, (int)(uint8_t)va_next(va));
            break; }
        case 's': {
            const uint32_t a = (uint32_t)va_next(va);
            spec[k++] = 's'; spec[k] = 0;
            const char* s = a ? (const char*)G(a) : "(null)";
            /* a long string goes straight to the output (tmp holds 512) */
            if (k == 2) { for (; *s; s++) PUT(*s); continue; }
            w = snprintf(tmp, sizeof tmp, spec, s);
            break; }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A': {
            const uint64_t a = va_next(va);
            double d;
            memcpy(&d, &a, 8);
            spec[k++] = conv; spec[k] = 0;
            w = snprintf(tmp, sizeof tmp, spec, d);
            break; }
        case 'n': {
            const uint32_t a = (uint32_t)va_next(va);
            if (a) vm_write32(a, (uint32_t)n);
            continue; }
        case '%': PUT('%'); continue;
        default: PUT('%'); PUT(conv); continue;
        }
        if (w > (int)sizeof tmp - 1) w = (int)sizeof tmp - 1;
        for (int i = 0; i < w; i++) PUT(tmp[i]);
    }
    if (cap) out[n < cap ? n : cap - 1] = 0;
#undef PUT
    return (int)n;
}

/* ---- sys_libc ---------------------------------------------------------------------------------------------------- */
static void hle_memcpy(ppu_context* c) { memcpy(G(c->gpr[3]), G(c->gpr[4]), (uint32_t)c->gpr[5]); }   /* r3 = dst */
static void hle_memmove(ppu_context* c) { memmove(G(c->gpr[3]), G(c->gpr[4]), (uint32_t)c->gpr[5]); }
static void hle_memset(ppu_context* c) { memset(G(c->gpr[3]), (int)c->gpr[4], (uint32_t)c->gpr[5]); }
static void hle_memcmp(ppu_context* c) { ret_s32(c, memcmp(G(c->gpr[3]), G(c->gpr[4]), (uint32_t)c->gpr[5])); }
static void hle_memchr(ppu_context* c)
{
    const uint8_t* p = (const uint8_t*)memchr(G(c->gpr[3]), (int)c->gpr[4], (uint32_t)c->gpr[5]);
    ret(c, p ? (uint32_t)(uintptr_t)p : 0);
}
static void hle_strlen(ppu_context* c) { ret(c, (uint32_t)strlen((const char*)G(c->gpr[3]))); }
static void hle_strcpy(ppu_context* c) { strcpy((char*)G(c->gpr[3]), (const char*)G(c->gpr[4])); }
static void hle_strncpy(ppu_context* c) { strncpy((char*)G(c->gpr[3]), (const char*)G(c->gpr[4]), (uint32_t)c->gpr[5]); }
static void hle_strcmp(ppu_context* c) { ret_s32(c, strcmp((const char*)G(c->gpr[3]), (const char*)G(c->gpr[4]))); }
static void hle_strcspn(ppu_context* c) { ret(c, (uint32_t)strcspn((const char*)G(c->gpr[3]), (const char*)G(c->gpr[4]))); }
static void hle_strstr(ppu_context* c)
{
    const char* p = strstr((const char*)G(c->gpr[3]), (const char*)G(c->gpr[4]));
    ret(c, p ? (uint32_t)(uintptr_t)p : 0);
}
static void hle_sprintf(ppu_context* c)
{
    va_guest va = { c, 2 };
    ret_s32(c, j360_vformat((char*)G(c->gpr[3]), 0x10000, (const char*)G(c->gpr[4]), &va));
}
static void hle_snprintf(ppu_context* c)
{
    va_guest va = { c, 3 };
    ret_s32(c, j360_vformat((char*)G(c->gpr[3]), (uint32_t)c->gpr[4], (const char*)G(c->gpr[5]), &va));
}
/* The C library's rand: the C standard's sample generator (RAND_MAX 32767). */
static uint32_t s_rand_seed = 1;
static void hle_rand(ppu_context* c)
{
    s_rand_seed = s_rand_seed * 1103515245u + 12345u;
    ret(c, (s_rand_seed >> 16) & 0x7FFFu);
}
static void hle_srand(ppu_context* c) { s_rand_seed = (uint32_t)c->gpr[3]; }

static void* guest_alloc(uint32_t size, uint32_t align)
{
    if (align < 16) align = 16;
    return _sys_memalign(align, size ? size : 1);
}
static void hle_free(ppu_context* c) { if ((uint32_t)c->gpr[3]) _sys_free(G(c->gpr[3])); }
/* mspace_memalign(mspace, align, size): every mspace is the one guest heap. */
static void hle_mspace_memalign(ppu_context* c)
{
    ret(c, (uint32_t)(uintptr_t)guest_alloc((uint32_t)c->gpr[5], (uint32_t)c->gpr[4]));
}

/* Guest blocks the C library hands out once: localeconv's struct and its strings, the multibyte states. */
static uint32_t s_static_block;
static uint32_t static_block(void)
{
    if (!s_static_block) {
        s_static_block = (uint32_t)(uintptr_t)guest_alloc(0x400, 16);
        memset(G(s_static_block), 0, 0x400);
        /* the "C" locale's lconv: ten char* (decimal_point ".", the rest ""), then CHAR_MAX bytes */
        const uint32_t dot = s_static_block + 0x100, empty = s_static_block + 0x104;
        vm_write32(dot, 0x2E000000u);
        for (unsigned i = 0; i < 10; i++) vm_write32(s_static_block + 4 * i, i == 0 ? dot : empty);
        memset(G(s_static_block + 40), 0x7F, 8);
    }
    return s_static_block;
}
static void hle_localeconv(ppu_context* c) { ret(c, static_block()); }
static void hle_getpmbstate(ppu_context* c) { ret(c, static_block() + 0x200); }
static void hle_getpwcstate(ppu_context* c) { ret(c, static_block() + 0x210); }
static void hle_nop(ppu_context* c) { (void)c; }

/* ---- sys_libm: float arguments in f1, f2; an int after one float in r4 (slots are positional) ------------------- */
static float F1(ppu_context* c) { return (float)c->fpr[1]; }
static float F2(ppu_context* c) { return (float)c->fpr[2]; }
static void retf(ppu_context* c, float v) { c->fpr[1] = (double)v; }
static void hle_floorf(ppu_context* c) { retf(c, floorf(F1(c))); }
static void hle_atanf(ppu_context* c) { retf(c, atanf(F1(c))); }
static void hle_asinf(ppu_context* c) { retf(c, asinf(F1(c))); }
static void hle_acosf(ppu_context* c) { retf(c, acosf(F1(c))); }
static void hle_tanf(ppu_context* c) { retf(c, tanf(F1(c))); }
static void hle_atan2f(ppu_context* c) { retf(c, atan2f(F1(c), F2(c))); }
static void hle_powf(ppu_context* c) { retf(c, powf(F1(c), F2(c))); }
/* _FSin(x, qoff): sin for qoff 0, cos for 1 (the quadrant offset Dinkumware's sinf/cosf pass). */
static void hle_fsin(ppu_context* c) { retf(c, ((uint32_t)c->gpr[4] & 1u) ? cosf(F1(c)) : sinf(F1(c))); }

/* ---- sys_libstdcxx ---------------------------------------------------------------------------------------------- */
static void hle_new(ppu_context* c) { ret(c, (uint32_t)(uintptr_t)guest_alloc((uint32_t)c->gpr[3], 16)); }
static void hle_new_aligned(ppu_context* c)
{
    ret(c, (uint32_t)(uintptr_t)guest_alloc((uint32_t)c->gpr[3], (uint32_t)c->gpr[4]));
}
/* The iostream and locale machinery. The modules' static constructors reach the first group; the rest are logged,
 * as a module that really formats through a stream would need the firmware's facets. */
static void hle_logged(ppu_context* c, const char* what)
{
    static int n;
    if (n++ < 40) fprintf(stderr, "[j360] libstdcxx %s (this 0x%08X, lr guest 0x%08X)\n", what, (uint32_t)c->gpr[3],
                          rh_guest_code(c->lr));
}
/* locale(): a locale object holds one pointer, to its implementation; a zeroed one has no facets. */
static uint32_t s_locimp;
static void hle_locale_ctor(ppu_context* c)
{
    hle_logged(c, "locale::locale()");
    if (!s_locimp) { s_locimp = (uint32_t)(uintptr_t)guest_alloc(0x100, 16); memset(G(s_locimp), 0, 0x100); }
    vm_write32((uint32_t)c->gpr[3], s_locimp);
}
static void hle_getfacet(ppu_context* c) { hle_logged(c, "locale::_Getfacet"); ret(c, 0); }
static void hle_locinfo_ctor(ppu_context* c) { hle_logged(c, "_Locinfo::_Locinfo(const char*)"); }
static void hle_facet_register(ppu_context* c) { hle_logged(c, "locale::facet::_Register"); }
static void hle_ios_init(ppu_context* c) { hle_logged(c, "ios_base::_Init"); }
/* ios_base::clear(state, reraise): _Mystate (+8) = state & _Statmask; an exception the mask (_Except, +12) asks for
 * is logged, not thrown. */
static void hle_ios_clear(ppu_context* c)
{
    const uint32_t ios = (uint32_t)c->gpr[3], st = (uint32_t)c->gpr[4] & 0x17u;
    vm_write32(ios + 8, st);
    if (st & vm_read32(ios + 12)) hle_logged(c, "ios_base::clear: the exception mask asks for a throw (not thrown)");
}
static void hle_ios_dtor(ppu_context* c) { hle_logged(c, "ios_base::~ios_base"); }
static void hle_xlen(ppu_context* c) { hle_logged(c, "_String_base::_Xlen (length_error)"); abort(); }
static void hle_xran(ppu_context* c) { hle_logged(c, "_String_base::_Xran (out_of_range)"); abort(); }

/* ---- the libraries' data: the modules' variable imports -------------------------------------------------------- */
/* The firmware loader points each variable import at the library's object; rehost.c patches the references
 * (rehost_scan.py lists them) with these. They sit in this image: guest memory is identity-mapped. */
enum { C_BB = 0x80, C_CN = 0x40, C_DI = 0x20, C_LO = 0x10, C_PU = 0x08, C_SP = 0x04, C_UP = 0x02, C_XD = 0x01,
       C_XB = 0x400 };
static struct {
    int16_t ctype[257], tolo[257], toup[257];   /* entry 0 is EOF; the exported pointers point at entry 1 */
    uint32_t p_ctype, p_tolo, p_toup, p_ctype_ptr;
    uint32_t fpz[4];                            /* std::_Fpz: a zero fpos_t */
    uint32_t badoff;                            /* std::_BADOFF: streamoff -1 */
    uint32_t id_cnt, ctype_id;                  /* std::locale::id::_Id_cnt, std::ctype<char>::id */
    uint32_t loc, locimp[64];                   /* the streams' locale: its _Locimp, no facets */
    uint32_t ostream_vt[16];                    /* basic_ostream<char>'s vtable: [0] the virtual base's offset */
    uint32_t cout[16], cerr[16];
    uint32_t unknown[64];                       /* any other variable: zeros */
} s_lib __attribute__((aligned(64)));
#define GA(p) ((uint32_t)(uintptr_t)(p))

/* std::cout and std::cerr: a basic_ostream<char> (its vtable pointer, then the virtual base basic_ios at +4:
 * ios_base's vtable, _Stdstr, _Mystate, _Except, _Fmtfl, _Prec, _Wide, _Arr, _Calls, _Ploc, then _Mystrbuf,
 * _Tiestr, _Fillch; the offsets the modules' inlined inserters read). No stream buffer and badbit set: an insert
 * fails before it reaches the buffer or the locale, so the modules' debug prints (the firmware sends them to the
 * TTY, which a retail console doesn't show) go nowhere. */
static void lib_stream(uint32_t* o, uint32_t flags, uint32_t tie)
{
    o[0] = GA(&s_lib.ostream_vt[3]);
    o[1] = GA(&s_lib.ostream_vt[3]);
    o[3] = 4;              /* badbit */
    o[5] = flags;          /* skipws | dec (| unitbuf) */
    o[6] = 6;              /* precision */
    o[10] = GA(&s_lib.loc);
    o[12] = tie;
    o[13] = 0x20000000u;   /* fill ' ' */
}

static void lib_init(void)
{
    for (int ch = 0; ch < 256; ch++) {
        int16_t k = 0;
        if (ch < 32 || ch == 127) k = C_BB;
        if (ch >= 9 && ch <= 13) k = C_CN | (ch == 9 ? C_XB : 0);
        if (ch == ' ') k = C_SP;
        if ((ch > 32 && ch < 48) || (ch > 57 && ch < 65) || (ch > 90 && ch < 97) || (ch > 122 && ch < 127)) k = C_PU;
        if (ch >= '0' && ch <= '9') k = C_DI | C_XD;
        if (ch >= 'A' && ch <= 'Z') k = C_UP | (ch <= 'F' ? C_XD : 0);
        if (ch >= 'a' && ch <= 'z') k = C_LO | (ch <= 'f' ? C_XD : 0);
        s_lib.ctype[ch + 1] = k;
        s_lib.tolo[ch + 1] = (int16_t)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
        s_lib.toup[ch + 1] = (int16_t)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
    }
    s_lib.tolo[0] = s_lib.toup[0] = -1;
    s_lib.p_ctype = s_lib.p_ctype_ptr = GA(&s_lib.ctype[1]);
    s_lib.p_tolo = GA(&s_lib.tolo[1]);
    s_lib.p_toup = GA(&s_lib.toup[1]);
    s_lib.badoff = 0xFFFFFFFFu;
    s_lib.loc = GA(s_lib.locimp);
    s_lib.ostream_vt[0] = 4;
    lib_stream(s_lib.cout, 0x201u, 0);
    lib_stream(s_lib.cerr, 0x203u, GA(s_lib.cout));
}

uint32_t rh_import_var(uint32_t nid, const char* module)
{
    static int ready;
    if (!ready) {
        lib_init();
        ready = 1;
#if !defined(F360_XSDK)
        /* 64-bit mode sign-extends a lis: the objects must sit below 2 GB (the console's 32-bit mode wraps) */
        if ((uint64_t)(uintptr_t)&s_lib + sizeof s_lib > 0x80000000ull)
            fprintf(stderr, "[j360] the library objects are above 2 GB (%p): the modules' references break\n",
                    (void*)&s_lib);
#endif
    }
    static const struct { uint32_t nid; const char* name; size_t off; } k[] = {
        { 0xD97B0687u, "_Ctype", offsetof(__typeof__(s_lib), p_ctype) },
        { 0x7BC88211u, "_Tolotab", offsetof(__typeof__(s_lib), p_tolo) },
        { 0xB5D2F53Bu, "_Touptab", offsetof(__typeof__(s_lib), p_toup) },
        { 0x67D1406Bu, "__ctype_ptr", offsetof(__typeof__(s_lib), p_ctype_ptr) },
        { 0x75E9739Cu, "std::_Fpz", offsetof(__typeof__(s_lib), fpz) },
        { 0xAF3F9196u, "std::_BADOFF", offsetof(__typeof__(s_lib), badoff) },
        { 0xF5F3A19Au, "std::locale::id::_Id_cnt", offsetof(__typeof__(s_lib), id_cnt) },
        { 0xF29D9F66u, "std::ctype<char>::id", offsetof(__typeof__(s_lib), ctype_id) },
        { 0xFCF4C338u, "std::cout", offsetof(__typeof__(s_lib), cout) },
        { 0x62D383A5u, "std::cerr", offsetof(__typeof__(s_lib), cerr) },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (k[i].nid == nid) return GA((const uint8_t*)&s_lib + k[i].off);
    fprintf(stderr, "[j360] %s imports variable 0x%08X, unknown: it reads zeros\n", module, nid);
    return GA(s_lib.unknown);
}

/* ---- imports ps3recomp lacks ------------------------------------------------------------------------------------ */
/* cellRec (gameplay video recording): not available. */
#define CELL_REC_ERROR_NOT_SUPPORTED 0x8002C1F0u   /* placeholder code in cellRec's range: negative, so it fails */
static void hle_rec_fail(ppu_context* c)
{
    static int n;
    if (n++ < 4) fprintf(stderr, "[j360] cellRec unavailable\n");
    ret_s32(c, (int32_t)CELL_REC_ERROR_NOT_SUPPORTED);
}
static void hle_rec_query(ppu_context* c) { ret(c, 0x100000); }
/* cellVideoOutGetScreenSize: no 3D display (what a 2D TV answers). */
static void hle_screen_size(ppu_context* c) { ret_s32(c, (int32_t)0x8002B22Du /* VALUE_IS_NOT_SET */); }

/* journey360 (round 8): the sound engine's modules lifted, not interpreted. Journey's WWS job manager (the policy
 * module at 0x6CD100, its SPU image id from work/spu_jobs/spu_jobs.c) streams one of five Boomrang module ELFs (mixers,
 * samplers, dynamics, output) into LS 0x4000 and runs it. The five are lifted (work/spu_elf: the image ids below, from
 * their fingerprints) but nothing made them resident, so all of the sound engine's DSP ran in the SPU interpreter.
 * Each module is named by the first 16 bytes of its code (spu_overlay_register_sig), read here from the EBOOT in guest
 * memory, and the runtime checks those bytes at LS 0x4000 before the job manager's dispatches there
 * (spu_wws_set_module_base). J360_WWS_LIFTED=0 leaves them to the interpreter (A/B); J360_WWS_PM_IMAGE=<id> names
 * another job-manager image. */
static void j360_wws_modules_register(void)
{
    static const struct { uint32_t ea; int image_id; } k_mod[] = {
        { 0x005FD880u, 482162079 }, { 0x00612580u, 314136942 }, { 0x00633F00u, 491447283 },
        { 0x00651480u, 275871960 }, { 0x0066BB00u, 297691538 },
    };
    extern void spu_overlay_register_sig(const uint8_t sig[16], int image_id);
    extern void spu_wws_set_module_base(int pm_image, uint32_t base);
    const char* off = getenv("J360_WWS_LIFTED");
    if (off && *off == '0') { fprintf(stderr, "[j360] WWS modules left to the SPU interpreter (J360_WWS_LIFTED=0)\n"); return; }
    extern int j360_wws_pm_image_id;   /* work/spu_jobs/spu_jobs.c (tools/lift_spu_jobs.py) */
    const char* pm = getenv("J360_WWS_PM_IMAGE");
    const int pm_image = pm && *pm ? atoi(pm) : j360_wws_pm_image_id;
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof k_mod / sizeof k_mod[0]; i++) {
        const uint8_t* e = (const uint8_t*)(uintptr_t)k_mod[i].ea;
        if (memcmp(e, "\x7F" "ELF", 4) != 0 || e[4] != 1 || e[5] != 2 || (e[18] << 8 | e[19]) != 0x17) {
            fprintf(stderr, "[j360] WWS module 0x%08X: not an SPU ELF here\n", k_mod[i].ea);
            continue;
        }
        const uint32_t phoff = (uint32_t)e[28] << 24 | (uint32_t)e[29] << 16 | (uint32_t)e[30] << 8 | e[31];
        const uint8_t* ph = e + phoff;
        const uint32_t p_off = (uint32_t)ph[4] << 24 | (uint32_t)ph[5] << 16 | (uint32_t)ph[6] << 8 | ph[7];
        const uint32_t p_va = (uint32_t)ph[8] << 24 | (uint32_t)ph[9] << 16 | (uint32_t)ph[10] << 8 | ph[11];
        if (p_va != 0x4000u) {
            fprintf(stderr, "[j360] WWS module 0x%08X: loads at LS 0x%X, not 0x4000\n", k_mod[i].ea, p_va);
            continue;
        }
        spu_overlay_register_sig(e + p_off, k_mod[i].image_id);
        n++;
    }
    spu_wws_set_module_base(pm_image, 0x4000u);
    fprintf(stderr, "[j360] %u WWS modules registered by their code's first 16 bytes (job manager: image %d)\n", n,
            pm_image);
}

void j360_hle_register(void)
{
    j360_wws_modules_register();
    static const struct { uint32_t nid; const char* name; void (*fn)(ppu_context*); } k[] = {
        { 0x26090058u, "sys_prx_load_module", hle_prx_load_module },
        { 0x9F18429Du, "sys_prx_start_module", hle_prx_start_module },
        { 0x80FB0C19u, "sys_prx_stop_module", hle_prx_stop_module },
        { 0xF0AECE0Du, "sys_prx_unload_module", hle_prx_unload_module },
        { 0x42B23552u, "sys_prx_register_library", hle_ok },
        { 0xD0EA47A7u, "sys_prx_unregister_library", hle_ok },
        { 0x45FE2FCEu, "_sys_spu_printf_initialize", hle_ok },
        { 0xDD3B27ACu, "_sys_spu_printf_finalize", hle_ok },
        { 0x39651E01u, "cellRecOpen", hle_rec_fail },
        { 0x4AC76585u, "cellRecClose", hle_rec_fail },
        { 0x964CD1B8u, "cellRecStart", hle_rec_fail },
        { 0x5B45439Du, "cellRecStop", hle_rec_fail },
        { 0xDBF22BD1u, "cellRecQueryMemSize", hle_rec_query },
        { 0xFAA275A4u, "cellVideoOutGetScreenSize", hle_screen_size },
        /* sys_libc */
        { 0x831D70A5u, "memcpy", hle_memcpy },
        { 0x5B162B7Fu, "memmove", hle_memmove },
        { 0x5909E3C4u, "memset", hle_memset },
        { 0xC3E14CBEu, "memcmp", hle_memcmp },
        { 0xCBAC7AD7u, "memchr", hle_memchr },
        { 0x2F45D39Cu, "strlen", hle_strlen },
        { 0x04A183FCu, "strcpy", hle_strcpy },
        { 0x8AB0ABC6u, "strncpy", hle_strncpy },
        { 0x3D85D6F8u, "strcmp", hle_strcmp },
        { 0xF7908E27u, "strcspn", hle_strcspn },
        { 0xC5C09834u, "strstr", hle_strstr },
        { 0x273B9711u, "sprintf", hle_sprintf },
        { 0x3A840AE3u, "snprintf", hle_snprintf },
        { 0x15BDCC00u, "rand", hle_rand },
        { 0x0D2A593Bu, "srand", hle_srand },
        { 0x77A602DDu, "free", hle_free },
        { 0xBA62681Fu, "mspace_memalign", hle_mspace_memalign },
        { 0x1098A99Du, "localeconv", hle_localeconv },
        { 0x53EB43A1u, "_Getpmbstate", hle_getpmbstate },
        { 0x59C1BB1Fu, "_Getpwcstate", hle_getpwcstate },
        { 0x7028DEA9u, "_Locksyslock", hle_nop },
        { 0x34E7C97Eu, "_Unlocksyslock", hle_nop },
        /* sys_libm */
        { 0x23B985F7u, "floorf", hle_floorf },
        { 0x3C057FBDu, "atanf", hle_atanf },
        { 0x411434BBu, "asinf", hle_asinf },
        { 0xDECE76A6u, "acosf", hle_acosf },
        { 0x705D9E24u, "f_acosf", hle_acosf },
        { 0xFB932A56u, "atan2f", hle_atan2f },
        { 0xABDCCC7Au, "f_atan2f", hle_atan2f },
        { 0x4DDB926Bu, "powf", hle_powf },
        { 0x00FDE072u, "f_powf", hle_powf },
        { 0xED9D1AC5u, "f_tanf", hle_tanf },
        { 0xB5E28191u, "_FSin", hle_fsin },
        /* sys_libstdcxx */
        { 0x83B2CC6Fu, "operator new(unsigned)", hle_new },
        { 0xF58E83A5u, "operator new[](unsigned)", hle_new },
        { 0xED3DA02Bu, "operator new(unsigned, unsigned)", hle_new_aligned },
        { 0xD84B3689u, "operator delete(void*)", hle_free },
        { 0x045E124Au, "operator delete[](void*)", hle_free },
        { 0x75824DE0u, "std::_Mutex::_Mutex()", hle_nop },
        { 0x1C3F1C4Fu, "std::_Mutex::~_Mutex()", hle_nop },
        { 0x577C2695u, "std::_Mutex::_Lock()", hle_nop },
        { 0xD356AEFDu, "std::_Mutex::_Unlock()", hle_nop },
        { 0x4BDA379Au, "std::ios_base::Init::Init()", hle_nop },
        { 0x186BCC94u, "std::ios_base::Init::~Init()", hle_nop },
        { 0x8FA764F3u, "std::_Winit::_Winit()", hle_nop },
        { 0xC612A38Eu, "std::_Winit::~_Winit()", hle_nop },
        { 0x660882E8u, "std::locale::locale()", hle_locale_ctor },
        { 0x0091A3FDu, "std::locale::_Getfacet(unsigned) const", hle_getfacet },
        { 0x605131D5u, "std::_Locinfo::_Locinfo(const char*)", hle_locinfo_ctor },
        { 0x5119680Bu, "std::_Locinfo::~_Locinfo()", hle_nop },
        { 0xE2B2AC5Au, "std::locale::facet::_Register()", hle_facet_register },
        { 0x3697BBD3u, "std::ios_base::_Init()", hle_ios_init },
        { 0x4952490Eu, "std::ios_base::clear(iostate, bool)", hle_ios_clear },
        { 0xD8B23008u, "std::ios_base::~ios_base()", hle_ios_dtor },
        { 0x683CA70Au, "std::_String_base::_Xlen() const", hle_xlen },
        { 0xC7931798u, "std::_String_base::_Xran() const", hle_xran },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) ps3_hle_register_ctx(k[i].nid, k[i].name, k[i].fn);
}
