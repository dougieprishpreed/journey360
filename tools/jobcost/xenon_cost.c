/* journey360 (round 10): a qemu plugin that costs the replayed SPURS jobs (console/platform/j360_jobrec.c,
 * J360_JOB_REPLAY) as a Xenon hardware thread would run them, roughly: one instruction a cycle (two threads share a
 * core), in order, results ready after the unit's latency, a load that meets a store still in the store queue held
 * until it drains, L1 data and instruction caches of 32 KB, a share of the L2, a two-bit branch predictor.
 *   qemu-ppc64 -plugin libxenon_cost.so,mark=<address of j360_job_mark>[,l2=<KB>][,top=<n>][,lines=<n>],out=<file>
 * The numbers that aren't measured come from public descriptions of the core; tools/jobcost/README.md says how the
 * whole compares with the console's own job times. */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

enum { R_FPR = 32, R_VR = 64, R_CR = 96, R_LR = 104, R_CTR, R_XER, R_N };
enum { S_ISSUE, S_INT, S_LOAD, S_VEC, S_VFP, S_FPU, S_CR, S_LHS, S_L2, S_MEM, S_ICACHE, S_BRANCH, S_SYNC, S_N };
static const char* const k_s[S_N] = { "issue", "int", "load", "vec", "vfp", "fpu", "cr", "lhs", "l2", "mem", "icache", "branch", "sync" };
typedef struct {
    uint64_t pc, n, st[S_N];
    const char* sym;
    int8_t src[6], dst[2], nsrc, ndst;
    uint8_t lat, why, load, store, branch, wide, hint;   /* hint 1: reads ahead, 2: a line cleared (j360_native.h) */    /* branch 1 conditional, 2 indirect, 3 return */
    int insn_id;
} op_t;
typedef struct { uint64_t n, cyc, st[S_N]; char* name; } sum_t;

static uint64_t s_mark, s_now, s_ready[R_N], s_jobs, s_job_t0, s_job_n0;
static uint8_t s_why[R_N];
/* the thread counted: the one that marks, or with other=1 every other (a replay's worker, tools/rsx_replay_vk.c) */
static unsigned s_cpu; static int s_other;
static int s_on, s_img, s_top = 14, s_lines = 14;
static uint64_t s_ninsn;
static char s_out[512];
static GHashTable* s_ops;
static uint64_t s_img_n[256], s_img_cyc[256], s_img_ins[256], s_img_st[256][S_N];
static op_t* s_prev;
/* store queue: the last write time of each 8-byte granule, hashed */
enum { SQ = 1 << 16 };
static struct { uint64_t g, t; } s_sq[SQ];
static uint64_t s_lhs = 51, s_l2lat = 40, s_memlat = 640;
/* caches: tags with an age */
typedef struct { int sets, ways; uint64_t* tag; uint64_t* age; uint64_t clock, miss, hit; } cache_t;
static cache_t s_l1d, s_l1i, s_l2, s_tlb;   /* s_tlb: 1,024 pages of 4 KB */
/* lines on their way in after a dcbt: when each is there; one line can follow another every s_gap cycles */
enum { FQ = 1 << 12 };
static struct { uint64_t line, t; } s_fill[FQ];
static uint64_t s_gap = 128, s_lastfill, s_tlblat = 370, s_stmiss = 92;
static void c_init(cache_t* c, int kb, int ways)
{
    c->ways = ways; c->sets = kb * 1024 / 128 / ways;
    c->tag = calloc((size_t)c->sets * ways, 8); c->age = calloc((size_t)c->sets * ways, 8);
}
static int c_hit(cache_t* c, uint64_t line, int alloc)
{
    const size_t b = (size_t)(line % (uint64_t)c->sets) * c->ways;
    size_t v = b;
    for (int w = 0; w < c->ways; w++) {
        if (c->tag[b + w] == line + 1) { c->age[b + w] = ++c->clock; c->hit++; return 1; }
        if (c->age[b + w] < c->age[v]) v = b + w;
    }
    c->miss++;
    if (alloc) { c->tag[v] = line + 1; c->age[v] = ++c->clock; }
    return 0;
}
static void addsrc(op_t* o, int r) { if (o->nsrc < 6) o->src[o->nsrc++] = (int8_t)r; }
static void adddst(op_t* o, int r) { if (o->ndst < 2) o->dst[o->ndst++] = (int8_t)r; }
static void decode(op_t* o, uint32_t w)
{
    const int op = w >> 26, d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31, c = w >> 6 & 31;
    o->lat = 2; o->why = S_INT;
#define VR(x) (R_VR + (x))
#define FR(x) (R_FPR + (x))
    if (op == 4) {
        const int x6 = w & 63, x11 = w & 2047;
        o->lat = 4; o->why = S_VEC;
        if (x6 >= 32 && x6 <= 47) {
            addsrc(o, VR(a)); addsrc(o, VR(b)); if (x6 != 44) addsrc(o, VR(c)); adddst(o, VR(d));
            if (x6 == 46 || x6 == 47) { o->lat = 12; o->why = S_VFP; }
            return;
        }
        if ((x11 & 63) == 6) {   /* vcmp* */
            addsrc(o, VR(a)); addsrc(o, VR(b)); adddst(o, VR(d));
            if (w & 1024) adddst(o, R_CR + 6);
            return;
        }
        if (x11 == 780 || x11 == 844 || x11 == 908) { adddst(o, VR(d)); return; }
        switch (x11) {
        case 10: case 74: case 1034: case 1098: o->lat = 12; o->why = S_VFP; break;
        case 266: case 330: case 394: case 458: o->lat = 14; o->why = S_VFP; break;
        case 522: case 586: case 650: case 714: case 778: case 842: case 906: case 970: o->lat = 12; o->why = S_VFP;
            addsrc(o, VR(b)); adddst(o, VR(d)); return;
        case 524: case 588: case 652: addsrc(o, VR(b)); adddst(o, VR(d)); return;
        }
        addsrc(o, VR(a)); addsrc(o, VR(b)); adddst(o, VR(d));
        return;
    }
    if (op >= 32 && op <= 55) {
        const int upd = op & 1, st = (op >= 36 && op <= 39) || (op >= 44 && op <= 45) || op == 47 || op >= 52, fp = op >= 48;
        if (a) addsrc(o, a);
        if ((op == 34 || op == 38) && !d && a && !(w & 0xFFFFu)) { o->hint = op == 34 ? 1 : 2; return; }   /* j360_native.h */
        if (st) { o->store = 1; addsrc(o, fp ? FR(d) : d); }
        else { o->load = 1; adddst(o, fp ? FR(d) : d); o->lat = fp ? 7 : 5; o->why = S_LOAD; }
        if (upd && op != 46 && op != 47) adddst(o, a);
        return;
    }
    if (op == 58) { if (a) addsrc(o, a); o->load = 1; adddst(o, d); o->lat = 5; o->why = S_LOAD; return; }
    if (op == 62) { if (a) addsrc(o, a); addsrc(o, d); o->store = 1; if ((w & 3) == 1) adddst(o, a); return; }
    if (op == 59 || op == 63) {
        const int x5 = w >> 1 & 31, x10 = w >> 1 & 1023;
        o->lat = 10; o->why = S_FPU;
        if (op == 63 && (x10 == 0 || x10 == 32)) { addsrc(o, FR(a)); addsrc(o, FR(b)); adddst(o, R_CR + (d >> 2)); return; }
        if (x5 == 18 || x5 == 22) o->lat = 50;
        if (x5 >= 18) { addsrc(o, FR(a)); if (x5 != 25) addsrc(o, FR(b)); if (x5 >= 23) addsrc(o, FR(c)); }
        else addsrc(o, FR(b));
        adddst(o, FR(d));
        return;
    }
    if (op == 16) { o->branch = 1; if (!(d & 16)) addsrc(o, R_CR + (a >> 2)); return; }
    if (op == 18) return;
    if (op == 19) {
        const int x = w >> 1 & 1023;
        if (x == 16) { o->branch = (d & 20) == 20 ? 3 : 1; addsrc(o, R_LR); if (!(d & 16)) addsrc(o, R_CR + (a >> 2)); }
        else if (x == 528) { o->branch = 2; addsrc(o, R_CTR); }
        else if (x == 0) { addsrc(o, R_CR + (a >> 2)); adddst(o, R_CR + (d >> 2)); o->why = S_CR; }
        else if (x != 150) { addsrc(o, R_CR + (a >> 2)); addsrc(o, R_CR + (b >> 2)); adddst(o, R_CR + (d >> 2)); o->why = S_CR; }
        return;
    }
    if (op == 7) { addsrc(o, a); adddst(o, d); o->lat = 7; return; }
    if (op == 10 || op == 11) { addsrc(o, a); adddst(o, R_CR + (d >> 2)); o->why = S_CR; return; }
    if (op == 8 || (op >= 12 && op <= 15)) { if (a) addsrc(o, a); adddst(o, d); if (op == 13) adddst(o, R_CR); return; }
    if (op == 20) { addsrc(o, a); addsrc(o, d); adddst(o, a); return; }
    if ((op >= 21 && op <= 30)) { addsrc(o, d); if (op == 23) addsrc(o, b); adddst(o, a); if (op == 28 || op == 29 || ((w & 1) && op != 24 && op != 25 && op != 26 && op != 27)) adddst(o, R_CR); return; }
    if (op == 31) {
        const int x = w >> 1 & 1023, x9 = x & 511;
        switch (x) {
        case 23: case 87: case 279: case 343: case 341: case 21: case 534: case 790: case 20: case 84:
        case 55: case 119: case 53: case 311: case 375: case 373:
            if (a) addsrc(o, a); addsrc(o, b); adddst(o, d); o->load = 1; o->lat = 5; o->why = S_LOAD;
            if (x == 55 || x == 119 || x == 53 || x == 311 || x == 375 || x == 373) adddst(o, a);
            return;
        case 103: case 359: case 7: case 39: case 71: case 519: case 551: case 775: case 807:
            if (a) addsrc(o, a); addsrc(o, b); adddst(o, VR(d)); o->load = 1; o->lat = 7; o->why = S_LOAD; return;
        case 6: case 38: if (a) addsrc(o, a); addsrc(o, b); adddst(o, VR(d)); o->lat = 5; o->why = S_LOAD; return;
        case 535: case 599: case 567: case 631: if (a) addsrc(o, a); addsrc(o, b); adddst(o, FR(d)); o->load = 1; o->lat = 7; o->why = S_LOAD; return;
        case 151: case 215: case 407: case 149: case 183: case 181: case 247: case 439: case 150: case 214: case 662: case 918:
            if (a) addsrc(o, a); addsrc(o, b); addsrc(o, d); o->store = 1;
            if (x == 183 || x == 181 || x == 247 || x == 439) adddst(o, a);
            if (x == 150 || x == 214) adddst(o, R_CR);
            return;
        case 231: case 487: case 135: case 167: case 199: case 647: case 679:
            if (a) addsrc(o, a); addsrc(o, b); addsrc(o, VR(d)); o->store = 1; return;
        case 663: case 727: case 983: if (a) addsrc(o, a); addsrc(o, b); addsrc(o, FR(d)); o->store = 1; return;
        case 0: case 32: addsrc(o, a); addsrc(o, b); adddst(o, R_CR + (d >> 2)); o->why = S_CR; return;
        case 19: for (int i = 0; i < 1; i++) addsrc(o, R_CR); adddst(o, d); o->lat = 12; o->why = S_CR; return;
        case 144: addsrc(o, d); adddst(o, R_CR); o->why = S_CR; return;
        case 339: addsrc(o, a == 8 ? R_LR : a == 9 ? R_CTR : R_XER); adddst(o, d); o->lat = 3; return;
        case 467: addsrc(o, d); adddst(o, a == 8 ? R_LR : a == 9 ? R_CTR : R_XER); o->lat = 3; return;
        case 598: o->why = S_SYNC; return;
        case 86: case 246: case 278: case 54: case 470: case 1014: if (a) addsrc(o, a); addsrc(o, b); return;
        case 28: case 444: case 316: case 124: case 60: case 412: case 476: case 284: case 24: case 536: case 792: case 27:
        case 539: case 794: addsrc(o, d); addsrc(o, b); adddst(o, a); if (w & 1) adddst(o, R_CR); return;
        case 26: case 58: case 954: case 922: case 986: case 824: case 826: case 827: addsrc(o, d); adddst(o, a);
            if (w & 1) adddst(o, R_CR); return;
        }
        addsrc(o, a); if (x9 != 104 && x9 != 200 && x9 != 202 && x9 != 232 && x9 != 234) addsrc(o, b);
        adddst(o, d); if (w & 1) adddst(o, R_CR);
        if (x9 == 235 || x9 == 75 || x9 == 11) o->lat = 7;
        if (x9 == 233 || x9 == 73 || x9 == 9) o->lat = 12;
        if (x9 == 491 || x9 == 459) o->lat = 38;
        if (x9 == 489 || x9 == 457) o->lat = 70;
    }
}

static uint8_t s_pred[1 << 14];
static uint64_t s_btb[1 << 12];
static inline void stall(op_t* o, int why, uint64_t c) { if (c) { o->st[why] += c; s_img_st[s_img][why] += c; s_now += c; } }
static void on_exec(unsigned cpu, void* u)
{
    if (!s_on || (cpu == s_cpu) == s_other) return;
    op_t* const o = u;
    /* the branch before, now that where it went is known */
    if (s_prev && s_prev->branch) {
        op_t* const p = s_prev;
        const int taken = o->pc != p->pc + 4;
        if (p->branch == 1) {
            uint8_t* c = &s_pred[p->pc >> 2 & 16383];
            if ((*c >= 2) != taken) stall(p, S_BRANCH, 24);
            if (taken) { if (*c < 3) ++*c; } else if (*c) --*c;
        } else if (p->branch == 2) {
            uint64_t* t = &s_btb[p->pc >> 2 & 4095];
            if (*t != o->pc) stall(p, S_BRANCH, 24);
            *t = o->pc;
        }
    }
    if (!s_prev || (o->pc >> 7) != (s_prev->pc >> 7)) {
        if (!c_hit(&s_l1i, o->pc >> 7, 1)) {
            const int seq = s_prev && (o->pc >> 7) == (s_prev->pc >> 7) + 1;
            if (c_hit(&s_l2, o->pc >> 7, 1)) stall(o, S_ICACHE, seq ? s_l2lat / 2 : s_l2lat);
            else stall(o, S_ICACHE, s_memlat);
        }
    }
    s_prev = o;
    s_now++; o->n++; s_ninsn++;
    o->st[S_ISSUE]++; s_img_st[s_img][S_ISSUE]++;
    uint64_t t = s_now; int why = S_INT;
    for (int i = 0; i < o->nsrc; i++) if (s_ready[o->src[i]] > t) { t = s_ready[o->src[i]]; why = s_why[o->src[i]]; }
    if (t > s_now) stall(o, why, t - s_now);
    if (o->why == S_SYNC) stall(o, S_SYNC, 53 * 3);
    for (int i = 0; i < o->ndst; i++) {
        const int r = o->dst[i], cr = r >= R_CR && r < R_LR;
        s_ready[r] = s_now + (cr ? (o->why == S_VEC ? 14u : 5u) : (o->load && i) ? 2u : o->lat);
        s_why[r] = cr ? S_CR : o->why;
    }
}
static void on_mem(unsigned cpu, qemu_plugin_meminfo_t info, uint64_t va, void* u)
{
    (void)cpu;
    op_t* const o = u;
    if (s_mark && va >= s_mark && va < s_mark + 256) {
        const int k = (int)(va - s_mark);
        if (k == 255) {
            if (s_on) { s_img_cyc[s_img] += s_now - s_job_t0; s_img_ins[s_img] += s_ninsn - s_job_n0; }
            s_on = 0;
        } else { s_on = 1; s_img = k; s_img_n[k]++; s_jobs++; s_job_t0 = s_now; s_job_n0 = s_ninsn; s_prev = NULL; s_cpu = cpu; }
        return;
    }
    if (!s_on || (cpu == s_cpu) == s_other) return;
    const unsigned size = 1u << qemu_plugin_mem_size_shift(info);
    const uint64_t g0 = va >> 3, g1 = (va + size - 1) >> 3, line = va >> 7;
    if (o->hint == 1) {   /* dcbt: dropped where the page isn't in the TLB, as measured */
        if (!c_hit(&s_tlb, va >> 12, 0) || c_hit(&s_l1d, line, 0)) return;
        c_hit(&s_l1d, line, 1);
        const int in_l2 = c_hit(&s_l2, line, 1);
        uint64_t t = s_now + (in_l2 ? s_l2lat : s_memlat);
        if (!in_l2) { if (t < s_lastfill + s_gap) t = s_lastfill + s_gap; s_lastfill = t; }
        s_fill[line & (FQ - 1)].line = line; s_fill[line & (FQ - 1)].t = t;
        return;
    }
    if (!c_hit(&s_tlb, va >> 12, 1)) stall(o, S_MEM, s_tlblat);
    if (o->hint == 2) { c_hit(&s_l1d, line, 0); c_hit(&s_l2, line, 1); stall(o, S_MEM, 16); return; }
    if (qemu_plugin_mem_is_store(info)) {
        for (uint64_t g = g0; g <= g1; g++) { s_sq[g & (SQ - 1)].g = g; s_sq[g & (SQ - 1)].t = s_now; }
        c_hit(&s_l1d, line, 0);
        if (!c_hit(&s_l2, line, 1)) stall(o, S_MEM, s_stmiss);
        return;
    }
    uint64_t rdy = 0; int why = S_LOAD;
    if (s_fill[line & (FQ - 1)].line == line && s_fill[line & (FQ - 1)].t > s_now) { rdy = s_fill[line & (FQ - 1)].t; why = S_MEM; }
    for (uint64_t g = g0; g <= g1; g++)
        if (s_sq[g & (SQ - 1)].g == g && s_sq[g & (SQ - 1)].t + s_lhs > s_now) {
            /* the load is held at issue: everything behind it waits too */
            const uint64_t c = s_sq[g & (SQ - 1)].t + s_lhs - s_now;
            stall(o, S_LHS, c);
        }
    if (!c_hit(&s_l1d, line, 1)) {
        if (c_hit(&s_l2, line, 1)) { if (rdy < s_now + s_l2lat) { rdy = s_now + s_l2lat; why = S_L2; } }
        else { rdy = s_now + s_memlat; why = S_MEM; }
    }
    if (o->ndst) {
        const int r = o->dst[0];
        const uint64_t base = s_now + o->lat;
        if (rdy > base) { if (rdy > s_ready[r]) { s_ready[r] = rdy; s_why[r] = (uint8_t)why; } }
        else if (base > s_ready[r]) { s_ready[r] = base; s_why[r] = S_LOAD; }
    }
}
static void on_tb(qemu_plugin_id_t id, struct qemu_plugin_tb* tb)
{
    (void)id;
    const size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn* in = qemu_plugin_tb_get_insn(tb, i);
        const uint64_t pc = qemu_plugin_insn_vaddr(in);
        op_t* o = g_hash_table_lookup(s_ops, (gpointer)pc);
        if (!o) {
            uint8_t b[4] = { 0 };
            qemu_plugin_insn_data(in, b, 4);
            o = g_new0(op_t, 1);
            o->pc = pc;
            o->sym = qemu_plugin_insn_symbol(in);
            decode(o, (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]);
            g_hash_table_insert(s_ops, (gpointer)pc, o);
        }
        qemu_plugin_register_vcpu_insn_exec_cb(in, on_exec, QEMU_PLUGIN_CB_NO_REGS, o);
        qemu_plugin_register_vcpu_mem_cb(in, on_mem, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, o);
    }
}
static uint64_t op_cyc(const op_t* o) { uint64_t c = 0; for (int i = 0; i < S_N; i++) c += o->st[i]; return c; }
static int by_cyc(const void* a, const void* b)
{
    const sum_t* x = *(sum_t* const*)a; const sum_t* y = *(sum_t* const*)b;
    return x->cyc < y->cyc ? 1 : x->cyc > y->cyc ? -1 : 0;
}
static int op_by_cyc(const void* a, const void* b)
{
    const uint64_t x = op_cyc(*(op_t* const*)a), y = op_cyc(*(op_t* const*)b);
    return x < y ? 1 : x > y ? -1 : 0;
}
static void st_print(FILE* f, const uint64_t* st, uint64_t cyc)
{
    for (int i = 0; i < S_N; i++) if (st[i] * 100 >= cyc) fprintf(f, " %s %.0f%%", k_s[i], 100.0 * (double)st[i] / (double)(cyc ? cyc : 1));
}
static void on_exit_cb(qemu_plugin_id_t id, void* u)
{
    (void)id; (void)u;
    FILE* f = s_out[0] ? fopen(s_out, "w") : stderr;
    if (!f) f = stderr;
    for (int k = 0; k < 256; k++) if (s_img_n[k]) {
        fprintf(f, "img %d jobs %" PRIu64 " insns %.0f cycles %.0f ms %.3f :", k, s_img_n[k], (double)s_img_ins[k] / s_img_n[k],
                (double)s_img_cyc[k] / s_img_n[k], (double)s_img_cyc[k] / s_img_n[k] / 3.2e6);
        st_print(f, s_img_st[k], s_img_cyc[k]);
        fprintf(f, "\n");
    }
    GHashTable* by = g_hash_table_new(g_str_hash, g_str_equal);
    GPtrArray* sums = g_ptr_array_new(); GPtrArray* ops = g_ptr_array_new();
    GHashTableIter it; gpointer kk, vv; uint64_t total = 0;
    g_hash_table_iter_init(&it, s_ops);
    while (g_hash_table_iter_next(&it, &kk, &vv)) {
        op_t* o = vv;
        if (!o->n) continue;
        const char* nm = o->sym ? o->sym : "?";
        sum_t* s = g_hash_table_lookup(by, nm);
        if (!s) { s = g_new0(sum_t, 1); s->name = (char*)nm; g_hash_table_insert(by, (gpointer)nm, s); g_ptr_array_add(sums, s); }
        const uint64_t c = op_cyc(o);
        s->n += o->n; s->cyc += c; total += c;
        for (int i = 0; i < S_N; i++) s->st[i] += o->st[i];
        g_ptr_array_add(ops, o);
    }
    g_ptr_array_sort(sums, by_cyc);
    fprintf(f, "functions (%.1f M cycles in all)\n", (double)total / 1e6);
    for (guint i = 0; i < sums->len && (int)i < s_top; i++) {
        sum_t* s = g_ptr_array_index(sums, i);
        fprintf(f, "  %5.1f%% %-44s insns %.2fM cycles %.2fM :", 100.0 * (double)s->cyc / (double)total, s->name, (double)s->n / 1e6, (double)s->cyc / 1e6);
        st_print(f, s->st, s->cyc);
        fprintf(f, "\n");
    }
    g_ptr_array_sort(ops, op_by_cyc);
    fprintf(f, "instructions\n");
    for (guint i = 0; i < ops->len && (int)i < s_lines; i++) {
        op_t* o = g_ptr_array_index(ops, i);
        fprintf(f, "  %5.2f%% %08" PRIx64 " %-40s x%" PRIu64 " :", 100.0 * (double)op_cyc(o) / (double)total, o->pc, o->sym ? o->sym : "?", o->n);
        st_print(f, o->st, op_cyc(o));
        fprintf(f, "\n");
    }
    if (f != stderr) fclose(f);
}
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t* info, int argc, char** argv)
{
    (void)info;
    int l2 = 512;
    for (int i = 0; i < argc; i++) {
        if (!strncmp(argv[i], "mark=", 5)) s_mark = strtoull(argv[i] + 5, NULL, 0);
        else if (!strncmp(argv[i], "l2=", 3)) l2 = atoi(argv[i] + 3);
        else if (!strncmp(argv[i], "top=", 4)) s_top = atoi(argv[i] + 4);
        else if (!strncmp(argv[i], "lines=", 6)) s_lines = atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "other=", 6)) s_other = atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "lhs=", 4)) s_lhs = strtoull(argv[i] + 4, NULL, 0);
        else if (!strncmp(argv[i], "out=", 4)) snprintf(s_out, sizeof s_out, "%s", argv[i] + 4);
    }
    c_init(&s_l1d, 32, 4); c_init(&s_l1i, 32, 2); c_init(&s_l2, l2, 8); c_init(&s_tlb, 128, 4);
    s_ops = g_hash_table_new(NULL, NULL);
    qemu_plugin_register_vcpu_tb_trans_cb(id, on_tb);
    qemu_plugin_register_atexit_cb(id, on_exit_cb, NULL);
    return 0;
}
