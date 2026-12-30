/* journey360 (2026-12-29): guest memory that nothing is using, packed.
 *
 * The seventh console boot ran out of memory as the title loaded: 305 MB of guest memory committed and the GPU still
 * short of ~70 MB. The title already holds the whole game's shared art (all 101 Wads, 145 MB unpacked), and a census of
 * the test host there found ~55% of it packs away (work/pager/packtest.c: 274 MB of blocks to 130). So: guest memory in
 * 64 KB blocks, each in one of these states, all of them changed here only:
 *
 *   NONE    reserved, no memory; a touch commits it (as rehost_xsdk.c demand_commit did)
 *   ACTIVE  resident and open
 *   PROBE   resident, closed (no access) to see whether anything still uses it; a touch opens it
 *   OUT     packed into the store and its memory given back; a touch unpacks it
 *   BUSY    one of the above, on its way to another: whoever made it so is alone with the block
 *
 * The pager's thread closes blocks and packs those nothing touched, harder as free memory falls (`level`). Faults come from
 * the platform's handler on any thread. The draw engine's write tracking (rsx_draw_engine.c) keeps closing single 4 KB
 * pages of RSX local memory; its calls come through j360_pager_protect, which remembers them while a block is away.
 *
 * Nothing in here touches guest memory by its address except the platform's take and fill, nor calls malloc: a fault can
 * come from inside either. J360_PAGER=0 turns the packing off (blocks are still committed through here). */
#include "j360_pager.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "j360_pack.h"

enum { NONE, ACTIVE, PROBE, OUT, BUSY };
#ifdef F360_XSDK
enum { BLOCKS = 0x3000, STORE_MB = 128 };
#else
enum { BLOCKS = 0x10000, STORE_MB = 160 };
#endif
enum { UNIT = 1024, UNITS = STORE_MB * 1024, PIECE_UNITS = 64, PIECES = UNITS / PIECE_UNITS, SPARE_PIECES = 8,
       PACK_CAP = 56 * 1024, PIN_MS = 10000 };

typedef struct {
    volatile uint8_t state;
    uint8_t  managed, refault;   /* times it came back soon after it was packed, 0-4: each doubles its wait */
    uint8_t  hard;               /* did not pack: left alone until hard_at + HARD_MS */
    uint16_t closed;             /* write tracking's pages */
    uint16_t bytes_hi;           /* packed size in units (0 with OUT: all zero) */
    uint32_t unit;               /* where in the store */
    volatile uint32_t stamp;     /* ms: last opened, closed or packed */
    uint32_t hard_at;
    uint16_t packed_len;         /* exact packed bytes (<= PACK_CAP) */
} block;

static block s_b[BLOCKS];
static uint8_t* s_store;
static uint32_t s_map[UNITS / 32];
static uint8_t s_piece_used[PIECES], s_piece_in[PIECES];
static unsigned s_spare;                 /* pieces in memory with nothing in them */
static volatile int s_store_lock, s_fill_lock;
static int s_on;
static volatile uint32_t s_want_mb;      /* j360_pager_room's callers */
static uint32_t s_scale = 1;             /* J360_PAGER_SCALE: the test host's slower clock */
static uint8_t s_fill_buf[J360_BLOCK] __attribute__((aligned(128)));
static uint8_t s_take_buf[J360_BLOCK] __attribute__((aligned(128)));
static uint8_t s_pack_buf[PACK_CAP] __attribute__((aligned(128)));
static uint16_t s_hash[1 << J360_HASH_BITS];
static volatile uint32_t s_n_out, s_n_zero, s_n_units, s_n_packs, s_n_fills, s_n_opens, s_n_closes, s_n_commits, s_n_hard,
                         s_n_fill_ms, s_n_soon, s_n_nomem, s_n_bad;

enum { STUCK_MS = 30000, RESERVE_MB = 4 };
static volatile uint32_t s_stuck_ea, s_stuck_state;   /* an access that has waited over a second */

static volatile uint32_t s_step, s_step_ea, s_step_at, s_level, s_rounds;   /* the thread's: 1 closing, 2 taking, 3 packing, 4 dropping, 0 asleep */
static void step(uint32_t what, uint32_t ea) { s_step_ea = ea; s_step_at = pgr_op_ms(); s_step = what; }

static void lock(volatile int* l)
{
    unsigned n = 0;
    while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) if (++n > 200) { pgr_op_sleep(1); n = 0; }
}
static void unlock(volatile int* l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }

/* The block's state, the block made BUSY. A sleep, not a yield: its holder may be a lower thread on this core. */
static int take_block(block* b)
{
    unsigned n = 0;
    for (;;) {
        uint8_t st = __atomic_load_n(&b->state, __ATOMIC_ACQUIRE);
        if (st != BUSY && __atomic_compare_exchange_n(&b->state, &st, BUSY, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return st;
        if (++n > 50) { pgr_op_sleep(1); n = 0; }
    }
}
static void give_block(block* b, int st) { __atomic_store_n(&b->state, (uint8_t)st, __ATOMIC_RELEASE); }
static int try_block(block* b, int from)
{
    uint8_t st = (uint8_t)from;
    return __atomic_compare_exchange_n(&b->state, &st, BUSY, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}
static block* at(uint32_t ea) { const uint32_t c = ea >> 16; return c < BLOCKS && s_b[c].managed ? &s_b[c] : NULL; }
static uint32_t ea_of(const block* b) { return (uint32_t)(b - s_b) << 16; }
static void add(volatile uint32_t* v, uint32_t n) { __atomic_fetch_add(v, n, __ATOMIC_RELAXED); }

/* ---- the store ---------------------------------------------------------------------------------------------------- */
static int unit_used(uint32_t u) { return (s_map[u >> 5] >> (u & 31)) & 1; }
static void units_mark(uint32_t u, uint32_t n, int used)
{
    for (uint32_t i = u; i < u + n; i++) {
        const uint32_t p = i / PIECE_UNITS;
        if (used) { s_map[i >> 5] |= 1u << (i & 31); if (!s_piece_used[p]++ && s_piece_in[p]) s_spare--; }
        else {
            s_map[i >> 5] &= ~(1u << (i & 31));
            if (!--s_piece_used[p]) {
                if (s_spare < SPARE_PIECES) s_spare++;
                else if (pgr_op_store_commit(p * J360_BLOCK, 0) == 0) s_piece_in[p] = 0;
                else s_spare++;
            }
        }
    }
}
/* First fit from the bottom, so the top empties. ~0 when full or its memory can't be had. */
static uint32_t store_put(const uint8_t* from, uint32_t bytes)
{
    const uint32_t n = (bytes + UNIT - 1u) / UNIT;
    uint32_t run = 0, got = ~0u;
    lock(&s_store_lock);
    for (uint32_t u = 0; u < UNITS; u++) {
        if (!run && !(u & 31) && s_map[u >> 5] == 0xFFFFFFFFu) { u += 31; continue; }
        if (unit_used(u)) { run = 0; continue; }
        if (++run == n) { got = u + 1u - n; break; }
    }
    if (got != ~0u)
        for (uint32_t p = got / PIECE_UNITS; p <= (got + n - 1u) / PIECE_UNITS; p++)
            if (!s_piece_in[p]) {
                if (pgr_op_store_commit(p * J360_BLOCK, 1) != 0) { got = ~0u; break; }
                s_piece_in[p] = 1;
                s_spare++;
            }
    if (got != ~0u) units_mark(got, n, 1);
    unlock(&s_store_lock);
    if (got != ~0u) { memcpy(s_store + (size_t)got * UNIT, from, bytes); add(&s_n_units, n); }
    return got;
}
static void store_free(uint32_t unit, uint32_t n)
{
    if (!n) return;
    lock(&s_store_lock);
    units_mark(unit, n, 0);
    unlock(&s_store_lock);
    add(&s_n_units, 0u - n);
}
/* A few pieces kept in hand: packing a block needs memory before it gives any back. */
static void store_spare(void)
{
    lock(&s_store_lock);
    for (uint32_t p = 0; p < PIECES && s_spare < SPARE_PIECES; p++)
        if (!s_piece_in[p]) {
            if (pgr_op_store_commit(p * J360_BLOCK, 1) != 0) break;
            s_piece_in[p] = 1;
            s_spare++;
        }
    unlock(&s_store_lock);
}

static void touch(block* b)   /* not over a pin (j360_pager_pin: a stamp still to come) */
{
    const uint32_t now = pgr_op_ms();
    if ((int32_t)(now - b->stamp) > 0) b->stamp = now;
}
/* ---- blocks back -------------------------------------------------------------------------------------------------- */
/* An OUT block (BUSY, the caller's) resident and open again; -1 when there's no memory for it (still OUT's contents). */
static int fill(block* b)
{
    const uint32_t t0 = pgr_op_ms(), n = b->bytes_hi;
    int r;
    if (!n) {
        r = pgr_op_fill(ea_of(b), NULL, b->closed);
        if (r == 0) add(&s_n_zero, ~0u);
    } else {
        lock(&s_fill_lock);
        if (!j360_unpack(s_store + (size_t)b->unit * UNIT, b->packed_len, s_fill_buf)) add(&s_n_bad, 1);
        r = pgr_op_fill(ea_of(b), s_fill_buf, b->closed);
        unlock(&s_fill_lock);
        if (r == 0) { store_free(b->unit, n); b->bytes_hi = 0; }
    }
    if (r) return -1;
    const uint32_t now = pgr_op_ms(), away = now - b->stamp;   /* huge under a pin */
    if (away < 5000u * s_scale) { if (b->refault < 4) b->refault++; add(&s_n_soon, 1); }
    else if (away > 30000u * s_scale) b->refault = 0;
    add(&s_n_out, ~0u);
    add(&s_n_fills, 1);
    add(&s_n_fill_ms, now - t0);
    return 0;
}

/* Any state to ACTIVE; -1 when no memory could be found for it (its state left as it was). */
static int activate(block* b)
{
    const uint32_t ea = ea_of(b), t0 = pgr_op_ms();
    for (;;) {
        const int st = take_block(b);
        /* The last few MB are the pager's own: a block packed needs room in the store before its memory comes back, and
         * with threads waiting for every page freed, nothing could be packed any more (the mock kernel's run, 2026-12-29). */
        int ok = !(s_on && (st == NONE || st == OUT) && pgr_op_free_mb() < RESERVE_MB);
        if (ok) switch (st) {
        case NONE:
            ok = pgr_op_commit(ea) == 0;
            if (ok) { b->closed = 0; b->refault = b->hard = 0; add(&s_n_commits, 1); }
            break;
        case PROBE:
            ok = pgr_op_open(ea, b->closed) == 0;
            if (ok) add(&s_n_opens, 1);
            break;
        case OUT:
            ok = fill(b) == 0;
            break;
        default: break;
        }
        if (ok) { touch(b); give_block(b, ACTIVE); return 0; }
        give_block(b, st);
        add(&s_n_nomem, 1);
        /* Short of memory, or a kernel call refused: both pass (the thread packs hardest while anyone waits). An access
         * given up on ends the title, so not before STUCK_MS, and the report says where one waits. */
        if (!s_on || pgr_op_ms() - t0 > STUCK_MS * s_scale) return -1;
        if (pgr_op_ms() - t0 > 1000u * s_scale) { s_stuck_ea = ea; s_stuck_state = (uint32_t)st; }
        (void)j360_pager_room(RESERVE_MB + 4, 200u * s_scale);
        pgr_op_sleep(1);
    }
}

/* A fault at ea. 1: the access can run again. 0: not the pager's (a page write tracking closed, or memory it doesn't
 * manage, or none left). 2: the access starts in an open page and runs into *next, which write tracking closed. 3: the
 * page was open already (another thread got there first): run it again, but not for ever. */
int j360_pager_fault(uint32_t ea, uint32_t* next)
{
    block* const b = at(ea);
    if (!b) return 0;
    const int was = __atomic_load_n(&b->state, __ATOMIC_ACQUIRE);
    if (was != ACTIVE && activate(b) != 0) return 0;
    if ((b->closed >> ((ea >> 12) & 15)) & 1) return 0;
    if (was == ACTIVE && (ea & 0xFFFu) >= 0xF80u) {   /* an unaligned access across a page's end reports its first byte */
        const uint32_t n = (ea | 0xFFFu) + 1u;
        block* const nb = at(n);
        if (nb) {
            if (__atomic_load_n(&nb->state, __ATOMIC_ACQUIRE) != ACTIVE) return activate(nb) == 0;
            if ((nb->closed >> ((n >> 12) & 15)) & 1) { *next = n; return 2; }
        }
    }
    return was == ACTIVE ? 3 : 1;
}

/* ---- the platform's memory calls ---------------------------------------------------------------------------------- */
void j360_pager_range(uint32_t lo, uint32_t hi, int committed)
{
    for (uint32_t c = (lo + 0xFFFFu) >> 16; c < hi >> 16 && c < BLOCKS; c++) {
        s_b[c].stamp = pgr_op_ms();
        s_b[c].state = committed ? ACTIVE : NONE;
        s_b[c].managed = 1;
    }
}
int j360_pager_on(void) { return s_on; }
int j360_pager_managed(uint32_t ea) { return at(ea) != NULL; }
int j360_pager_present(uint32_t ea)
{
    const block* const b = at(ea);
    return b ? __atomic_load_n(&b->state, __ATOMIC_ACQUIRE) != NONE : -1;
}
int j360_pager_commit(uint32_t ea, uint32_t bytes)
{
    if (!bytes) return 0;
    for (uint32_t c = ea >> 16; c <= (ea + bytes - 1u) >> 16; c++) {
        block* const b = at(c << 16);
        if (!b) return -1;
        if (__atomic_load_n(&b->state, __ATOMIC_ACQUIRE) != ACTIVE) { if (activate(b) != 0) return -1; }
        else touch(b);
    }
    return 0;
}
void j360_pager_free(uint32_t ea, uint32_t bytes)
{
    for (uint32_t c = (ea + 0xFFFFu) >> 16; c < (ea + bytes) >> 16; c++) {
        block* const b = at(c << 16);
        if (!b) continue;
        const int st = take_block(b);
        if (st == OUT) {
            if (b->bytes_hi) store_free(b->unit, b->bytes_hi); else add(&s_n_zero, ~0u);
            b->bytes_hi = 0;
            add(&s_n_out, ~0u);
        } else if (st != NONE) (void)pgr_op_drop(c << 16);
        b->closed = 0;
        b->refault = b->hard = 0;
        give_block(b, NONE);
    }
}
int j360_pager_protect(uint32_t ea, uint32_t bytes, int noaccess)
{
    int r = 0;
    for (uint32_t a = ea; bytes; ) {
        const uint32_t left = 0x10000u - (a & 0xFFFFu), n = bytes < left ? bytes : left;
        const uint32_t p0 = (a >> 12) & 15, p1 = ((a & 0xFFFFu) + n - 1u) >> 12;
        const uint16_t mask = (uint16_t)((0xFFFFu >> (15 - p1)) & (0xFFFFu << p0));
        block* const b = at(a);
        if (!b) return -1;
        if (!noaccess && __atomic_load_n(&b->state, __ATOMIC_ACQUIRE) != ACTIVE && activate(b) != 0) return -1;
        const int st = take_block(b);
        if (st == ACTIVE) {
            int no = pgr_op_protect(a, n, noaccess);
            for (unsigned k = 0; no && !noaccess && k < 20; k++) {   /* a page left closed ends the title: asked again */
                pgr_op_sleep(1);
                no = pgr_op_protect(a, n, 0);
            }
            if (no) r = -1;
            else {
                b->closed = noaccess ? (uint16_t)(b->closed | mask) : (uint16_t)(b->closed & ~mask);
                touch(b);
            }
        } else if (noaccess) b->closed |= mask;           /* applied when the block opens */
        else { give_block(b, st); continue; }             /* closed again meanwhile: once more */
        give_block(b, st);
        a += n;
        bytes -= n;
    }
    return r;
}
/* A page closed that write tracking doesn't know (forgotten while a thread was faulting on it) must not end the title. */
int j360_pager_rescue(uint32_t ea)
{
    static volatile uint32_t last, again, n;
    if (!at(ea)) return 0;
    if (last != ea) { last = ea; again = 0; }
    if (++again > 1000u) return 0;
    if (j360_pager_protect(ea & ~0xFFFu, 0x1000u, 0) != 0) return 0;
    if (__atomic_fetch_add(&n, 1, __ATOMIC_RELAXED) < 16) {
        char line[120];
        snprintf(line, sizeof line, "[pager] a page nobody claims was touched: 0x%08X opened", (unsigned)ea);
        pgr_op_log(line);
    }
    return 1;
}
/* Before the caller touches the pages and hands them to the kernel. Each block's stamp is set while the block is held:
 * the pager looks at it again once it holds the block itself, so none it was about to close is closed after this. */
void j360_pager_pin(uint32_t ea, uint32_t bytes)
{
    if (!s_on || !bytes) return;
    const uint32_t until = pgr_op_ms() + PIN_MS * s_scale;
    for (uint32_t c = ea >> 16; c <= (ea + bytes - 1u) >> 16; c++) {
        block* const b = at(c << 16);
        if (!b) continue;
        const int st = take_block(b);
        b->stamp = until;
        give_block(b, st);
    }
}
int j360_pager_room(uint32_t mb, uint32_t wait_ms)
{
    if (!s_on) return pgr_op_free_mb() >= mb;
    const uint32_t t0 = pgr_op_ms();
    for (;;) {
        if (pgr_op_free_mb() >= mb) return 1;
        uint32_t w = __atomic_load_n(&s_want_mb, __ATOMIC_RELAXED);
        while (w < mb && !__atomic_compare_exchange_n(&s_want_mb, &w, mb, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) { }
        if (pgr_op_ms() - t0 > wait_ms) return 0;
        pgr_op_sleep(2);
    }
}

/* ---- the thread ------------------------------------------------------------------------------------------------------ */
/* A PROBE block packed and given back. 1 done, 0 not (touched meanwhile, or it doesn't pack), -1 the store is full. */
static int evict(block* b)
{
    const uint32_t ea = ea_of(b);
    if (!try_block(b, PROBE)) return 0;
    step(2, ea);
    const int got = pgr_op_take(ea, s_take_buf) == 0;
    step(3, ea);
    give_block(b, PROBE);   /* a touch from here on opens it, and only this thread closes: PROBE below means untouched */
    if (!got) return 0;
    uint32_t any = 0, len = 0, unit = 0, units = 0;
    const uint32_t* const w = (const uint32_t*)(const void*)s_take_buf;
    for (uint32_t i = 0; i < J360_BLOCK / 4 && !any; i += 8)
        any = w[i] | w[i + 1] | w[i + 2] | w[i + 3] | w[i + 4] | w[i + 5] | w[i + 6] | w[i + 7];
    if (any) {
        len = j360_pack(s_take_buf, s_pack_buf, PACK_CAP, s_hash);
        if (!len) {
            if (try_block(b, PROBE)) { b->hard = 1; b->hard_at = pgr_op_ms(); give_block(b, PROBE); }
            add(&s_n_hard, 1);
            return 0;
        }
        units = (len + UNIT - 1u) / UNIT;
        unit = store_put(s_pack_buf, len);
        if (unit == ~0u) return -1;
    }
    step(4, ea);
    if (!try_block(b, PROBE)) { store_free(unit, units); return 0; }
    if ((int32_t)(pgr_op_ms() - b->stamp) < 0 || pgr_op_drop(ea) != 0) {   /* pinned since it was picked: left alone, pin and all */
        give_block(b, PROBE);
        store_free(unit, units);
        return 0;
    }
    b->unit = unit;
    b->bytes_hi = (uint16_t)units;
    b->packed_len = (uint16_t)len;
    b->stamp = pgr_op_ms();
    add(&s_n_out, 1);
    if (!units) add(&s_n_zero, 1);
    add(&s_n_packs, 1);
    give_block(b, OUT);
    return 1;
}

unsigned j360_pager_resident_kb(void)
{
    unsigned n = 0, in = 0;
    for (uint32_t c = 0; c < BLOCKS; c++) n += s_b[c].managed && s_b[c].state != NONE && s_b[c].state != OUT;
    for (unsigned p = 0; p < PIECES; p++) in += s_piece_in[p];
    return (n + in) * 64u;
}

static void report(unsigned level)
{
    char line[500];
    unsigned st[4] = { 0 };
    for (uint32_t c = 0; c < BLOCKS; c++) if (s_b[c].managed && s_b[c].state < BUSY) st[s_b[c].state]++;
    unsigned in = 0;
    for (unsigned p = 0; p < PIECES; p++) in += s_piece_in[p];
    const int got = snprintf(line, sizeof line, "[pager] %u MB free, level %u; blocks (64 KB): %u open, %u closed, %u packed (%u of them "
             "zero) into %.1f MB (%.1f MB of store); so far %u packed, %u back (%u within 5 s, %u ms in all), %u opened, "
             "%u closed, %u committed, %u would not pack, %u waits for memory, %u BAD", (unsigned)pgr_op_free_mb(), level,
             st[ACTIVE], st[PROBE], st[OUT], (unsigned)s_n_zero, s_n_units / 1024.0, in / 16.0, (unsigned)s_n_packs,
             (unsigned)s_n_fills, (unsigned)s_n_soon, (unsigned)s_n_fill_ms, (unsigned)s_n_opens, (unsigned)s_n_closes,
             (unsigned)s_n_commits, (unsigned)s_n_hard, (unsigned)s_n_nomem, (unsigned)s_n_bad);
    if (got > 0 && (unsigned)got < sizeof line) (void)pgr_op_stats(line + got, (unsigned)sizeof line - (unsigned)got);
    pgr_op_log(line);
}

static void* pager_main(void* arg)
{
    (void)arg;
    pgr_op_thread();
    /* by level: free MB it starts under, ms open before a block is closed, ms closed before it is packed, blocks looked
     * at and packed a round, the round's sleep */
    static const struct { uint32_t under, open, closed; unsigned look, pack, sleep; } L[5] = {
        { ~0u, 0, 0, 0, 0, 100 }, { 56, 2000, 3000, 256, 2, 30 }, { 36, 500, 1000, 1024, 8, 10 }, { 22, 100, 200, BLOCKS, 32, 2 },
        { 0, 15, 15, BLOCKS, 32, 1 } };   /* a thread is waiting for memory */
    static const uint32_t hard_ms = 60000;
    uint32_t hand = 0, said = pgr_op_ms();
    uint32_t said_n = 0;
    for (;;) {
        const uint32_t freed = pgr_op_free_mb(), want = __atomic_load_n(&s_want_mb, __ATOMIC_RELAXED);
        unsigned lv = 0;
        for (unsigned i = 1; i < 4; i++) if (freed < L[i].under) lv = i;
        if (want) { if (freed >= want) (void)__sync_bool_compare_and_swap(&s_want_mb, want, 0); else lv = 4; }
        if (lv) store_spare();
        unsigned packed = 0;
        for (unsigned k = 0; k < L[lv].look && packed < L[lv].pack; k++) {
            block* const b = &s_b[hand];
            if (++hand == BLOCKS) hand = 0;
            if (!b->managed) continue;
            const uint8_t st = __atomic_load_n(&b->state, __ATOMIC_ACQUIRE);
            const int32_t age = (int32_t)(pgr_op_ms() - b->stamp);
            const unsigned slow = b->refault;
            if (st == ACTIVE && age >= (int32_t)(L[lv].open * s_scale << slow)) {
                if (!try_block(b, ACTIVE)) continue;
                if ((int32_t)(pgr_op_ms() - b->stamp) < (int32_t)(L[lv].open * s_scale << slow)) { give_block(b, ACTIVE); continue; }
                const int shut = b->closed == 0xFFFFu;   /* write tracking has it all closed: known untouched since */
                if (!shut) step(1, ea_of(b));
                if (!shut && pgr_op_close(ea_of(b)) != 0) { give_block(b, ACTIVE); continue; }
                if (!shut) b->stamp = pgr_op_ms();
                add(&s_n_closes, 1);
                give_block(b, PROBE);
            } else if (st == PROBE && age >= (int32_t)(L[lv].closed * s_scale << slow) &&
                       !(b->hard && pgr_op_ms() - b->hard_at < hard_ms * s_scale)) {
                b->hard = 0;
                const int r = evict(b);
                if (r > 0) packed++;
                if (r < 0) break;
            }
        }
        const uint32_t now = pgr_op_ms(), n = s_n_packs + s_n_fills;
        if (now - said >= 5000u * s_scale && (n != said_n || now - said >= 60000u * s_scale)) { said = now; said_n = n; report(lv); }
        const uint32_t stuck = s_stuck_ea;
        if (stuck) {
            char line[160];
            snprintf(line, sizeof line, "[pager] an access to 0x%08X (%s) waited over a second for memory; %u MB free", (unsigned)stuck,
                     s_stuck_state == OUT ? "packed" : s_stuck_state == NONE ? "never touched" : "closed", (unsigned)freed);
            s_stuck_ea = 0;
            static uint32_t lines;
            if (lines++ < 40) pgr_op_log(line);
        }
        s_level = lv;
        s_rounds++;
        step(0, 0);
        pgr_op_sleep(L[lv].sleep);
    }
    return NULL;
}

unsigned j360_pager_watch(char* to, unsigned bytes)
{
    static const char* const name[5] = { "asleep", "closing", "taking", "packing", "dropping" };
    const uint32_t s = s_step, now = pgr_op_ms();
    const int n = snprintf(to, bytes, "pager %s: round %u level %u, %s %08X for %u ms; %u packed %u back %u committed, %u waits, "
                           "locks store %d fill %d, wanted %u MB", s_on ? "on" : "off", (unsigned)s_rounds, (unsigned)s_level,
                           name[s < 5 ? s : 0], (unsigned)s_step_ea, (unsigned)(now - s_step_at), (unsigned)s_n_packs,
                           (unsigned)s_n_fills, (unsigned)s_n_commits, (unsigned)s_n_nomem, s_store_lock, s_fill_lock,
                           (unsigned)s_want_mb);
    return n < 0 ? 0 : (unsigned)n < bytes ? (unsigned)n : bytes - 1u;
}

/* The block at ea, resident and open: closed and opened by a touch, then packed and brought back by a touch from here
 * (through the platform's fault handler). The caller compares the bytes. Before j360_pager_start's thread. */
int j360_pager_check(uint32_t ea)
{
    block* const b = at(ea);
    if (!b || !s_store) return -1;
    for (int out = 0; out < 2; out++) {
        if (!try_block(b, ACTIVE)) return -2;
        if (pgr_op_close(ea) != 0) { give_block(b, ACTIVE); return -3; }
        give_block(b, PROBE);
        int r = !out;
        for (unsigned k = 0; k < 100 && !r; k++) if ((r = evict(b)) == 0) pgr_op_sleep(1);   /* a stop can miss */
        if (r != 1) { (void)activate(b); return -4; }
        static volatile uint32_t seen;
        seen = *(volatile uint32_t*)(uintptr_t)(ea + 0x8000u);   /* used: Xenia drops a load nothing uses */
        if (b->state != ACTIVE) return -5;
    }
    s_n_packs = s_n_fills = s_n_soon = s_n_opens = s_n_closes = 0;
    b->refault = 0;
    return 0;
}

int j360_pager_store(void)
{
    if (!s_store) s_store = pgr_op_store((uint32_t)STORE_MB << 20);
    if (s_store) store_spare();
    return s_store ? 0 : -1;
}

int j360_pager_start(void)
{
    const char* const e = getenv("J360_PAGER");
    const char* const sc = getenv("J360_PAGER_SCALE");
    if (sc && atoi(sc) > 0) s_scale = (uint32_t)atoi(sc);
    if (e && *e == '0') { pgr_op_log("[pager] off (J360_PAGER=0)"); return -1; }
    if (j360_pager_store() != 0) { pgr_op_log("[pager] off: no address space for the store"); return -1; }
    pthread_attr_t a;
    pthread_t t;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, sizeof(void*) == 8 ? 256u << 10 : 64u << 10);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    s_on = 1;
    if (pthread_create(&t, &a, pager_main, NULL) != 0) { s_on = 0; pgr_op_log("[pager] off: no thread"); return -1; }
    pgr_op_log("[pager] on: guest memory nothing touches is packed as free memory falls under 56 MB");
    return 0;
}
