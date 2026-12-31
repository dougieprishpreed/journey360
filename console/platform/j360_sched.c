/* journey360 (round 11): which hardware thread each kind of thread lives on, and the job workers' priorities, for the
 * console and (J360_HW_SCHED) the ppc64 test host.
 *
 * On the Xbox 360 a thread gets no time at all while one of a higher priority on its hardware thread stays runnable. The
 * ninth console boot stood on a black screen for good because of it: the renderer polled for commands at the default
 * priority on hardware thread 2 without ever sleeping, a job worker sat there at -2, and once that worker had taken a job
 * (LoadCell, 0x193EB500) no time came to run it; the chain's SYNC, the loader and the main thread waited on that job. The
 * eighth boot's sand job at 10-16 s a frame on hardware thread 5 was the same thing. Linux never starves a thread, so no
 * test run showed it.
 *
 * So a worker holds a low priority only where that can't stop anyone else:
 *  - parked, on a semaphore of its own: it wakes when its hardware thread has time, so a worker beside a busy thread
 *    leaves the job to the others (hw27);
 *  - in a job's own work.
 * With the pool's lock in hand it is at the default priority: a critical section passed to a starved waiter would stop
 * everyone behind it. And a guard above everything looks every few ms for a worker whose job has gone on for LATE_MS (or
 * whose waking up has for WOKEN_LATE_MS), and gives it the default priority until it is done: two threads at one priority
 * take turns of 20 ms, so whatever else is wrong a job always goes on. J360_JOB_GUARD=0: no guard (to show the hang on
 * the test host).
 *
 * The test host: J360_HW_SCHED=<first CPU> pins the game's threads to six CPUs as the console's roles are placed, under
 * SCHED_RR with the console's relative priorities, which starves as the console does. notes/HANDOFF.md, round 11, has the
 * runs. */
#include "rehost.h"

#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(F360_XSDK)
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/thread.h"
#endif

#if defined(F360_XSDK)
typedef pthread_t sched_id;
#else
#include <sys/syscall.h>
typedef pid_t sched_id;             /* the kernel's thread id */
#endif
enum { WORKERS = 8, LATE_MS = 8, WOKEN_LATE_MS = 100, GUARD_MS = 2, JOB_PRIORITY = -2, RAISED_PRIORITY = 4, REPORT_MS = 10000 };
enum { W_NONE, W_PARKED, W_WOKEN, W_POOL, W_JOB, W_SPU, W_AFTER };
static const char* const k_state[] = { "-", "parked", "woken", "pool", "before", "spu", "after" };

static struct {
    sched_id thread;
    sem_t park;
    volatile uint32_t state, since;     /* W_*, and when (ms) it was woken or took its job */
    volatile uint32_t jobs, raises;     /* jobs begun; times the guard raised it */
    volatile uint32_t worst;            /* the longest job, ms, since the last report */
    unsigned hw;
} s_w[WORKERS];
static int s_first_cpu = -1;            /* the test host's J360_HW_SCHED */
static int s_guard = 1;

static uint32_t now_ms32(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u);
}
/* A relative priority, as KeSetBasePriorityThread's. No lock may be taken here, on either host: a worker that lowers
 * itself can be starved before this returns, and the guard must still get in (glibc's pthread_setschedparam locks the
 * thread's record, and stopped the guard for good in run172; xsdk's is the kernel call alone). */
#if defined(F360_XSDK)
static sched_id self_id(void) { return pthread_self(); }
static void set_priority(sched_id t, int priority)
{
    (void)xsdk_thread_set_priority(xsdk_pthread_handle(t), priority, NULL);
}
#else
static sched_id self_id(void) { return (pid_t)syscall(SYS_gettid); }
static void set_priority(sched_id t, int priority)
{
    if (s_first_cpu < 0) return;
    const struct sched_param p = { .sched_priority = 10 + priority };
    (void)sched_setscheduler(t, SCHED_RR, &p);
}
#endif
static void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char* fmt, ...)
{
    char line[420];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
#if defined(F360_XSDK)
    xsdk_log_write("%s", line);
#else
    fprintf(stderr, "%s\n", line);
#endif
}

/* ---- hardware threads ---------------------------------------------------------------------------------------- */
/* 3 cores, 2 hardware threads each. The game's main thread keeps 0; its other PPU threads share 1, as on the PS3's
 * second PPU thread; the renderer (FIFO drain and Vulkan) has 2 to itself; SPU work takes 3 to 5 in turn; the
 * xsdk audio callback is on 4 already (GUIDE.md, Audio); the log flusher and the heartbeat sit on 5. Until this,
 * every thread ran on the main thread's hardware thread 0: the first two hardware runs. */
/* hw22: SPU work no longer takes 3 to 5 in turn. The sound engine's task keeps its SPU thread busy ~97% of the time
 * (real work: ~54,000 DMAs a second, 77% of a PC core), and hw21's job workers, placed in turn among the SPU threads,
 * shared its hardware thread: a job there waited out the other thread's time slice (images 2 and 8 at 10-12 ms a job,
 * from 0.4-0.6), and the main thread waited for the list's last job. So every SPU thread goes to 5, beside the log
 * flusher and the heartbeat, and the job list workers (F360_HW_JOB) to 3 and 1 in turn, which share their cores
 * with the renderer and the main thread but no hardware thread with anything busy; 4 is the audio output's. */
/* hw24: 3, 4, 1. hw22's second worker on 1 took the game's threads' turns there (images 2 and 8 at 2.0-2.2 ms a job,
 * from 0.4-0.6 in hw17-hw20); 4 holds only the audio output's mixer and feeder, which wake briefly and outrank a
 * worker (priority -2, below). A third worker takes 1, where it yields to the game's threads. */
/* hw35: 0, 4, 1. The renderer's walk (2) was the frame's bottleneck in hw34 (busy ~89% of the time in the first level)
 * and shared its core with the backend's thread (3, ~16% busy) and the worker there (~24%). That worker goes to 0, the
 * main thread's: below it in priority, so it takes the hardware thread while the main thread waits, and the main thread
 * waits mostly on these job lists and on the renderer. */
/* hw56b: a fourth on 5, the SPU threads', at -2 below them (SPURS_JOB_WORKERS=4, f360_defaults.h): it takes the
 * hardware thread while the sound engine sleeps, which hw56's 250 ms reverb impulse leaves it doing more. */
/* journey360 (round 10): 0, 4, 1, 3, 2, none on 5. Its SPU threads never let a -2 thread run for seconds on end: on the
 * eighth console boot a sand job sat there 10 to 16 s a frame while its 15 siblings took 0.2 s each. 3 holds the
 * chains' walkers, which only queue work now; 2 the renderer, which since round 11 sleeps when it has nothing to do
 * (rehost_main.c frame_clock: "asleep 90%" in round 10's logs was its polling). */
static const uint32_t k_job_hw[5] = { 0, 4, 1, 3, 2 };
/* hw68: the job chain's walker's hardware thread: F360_JC_HW=<n>, else 3; the A/B's mode 2 (ab2) 1, as hw60-hw67 */
unsigned f360_chain_hw(int ab2)
{
    if (ab2) return 1u;
    static int v = -1;
    if (v < 0) { const char* e = getenv("F360_JC_HW"); v = (e && *e >= '0' && *e <= '5') ? *e - '0' : 3; }
    return (unsigned)v;
}
unsigned j360_role_hw(unsigned role)
{
    static volatile uint32_t job_next;
    switch (role) {
    case F360_HW_GUEST:   return 1;
    case F360_HW_RENDER:  return 2;
    case F360_HW_SPU:     return 5;
    case F360_HW_AUDIO:   return 4;
    case F360_HW_JOB:     return k_job_hw[__atomic_fetch_add(&job_next, 1, __ATOMIC_RELAXED) % 5];
    /* hw34: the backend's thread (rsx_be_thread.c) beside the renderer's on its core, at the default priority: above
     * the job worker there (-2). F360_BE_HW=<n> puts it elsewhere. */
    case F360_HW_BACKEND: { const char* e = getenv("F360_BE_HW");
                            return (e && *e >= '0' && *e <= '5') ? (uint32_t)(*e - '0') : 4u; }   /* hw64: 4 (hw62-63's A/B) */
    case F360_HW_SAMPLER: return 0;   /* hw36: wakes each ms for a few loads; beside the main thread */
    /* hw39: the movie decoder on 0, the main thread's (which mostly waits while a movie plays). hw38 put it on 3, whose
     * core's other thread, the renderer's walk, spent ~24 ms on each new picture's texture: decode 26.8 ms, conversion
     * 13.4, ~13 pictures a second shown. */
    case F360_HW_MOVIE:   return 0;
    /* hw60: the job chain's walker on 1, below the game's threads there (t10, t11: the render thread's per-frame finish
     * must not wait out a 20 ms turn) and above the job worker (-2). F360_JC_HW=<n> puts it elsewhere. */
    /* hw68: on 3, the walk's core's other half (idle since hw64 moved the backend's worker to 4). On 1 the walker sat
     * below the main thread: a frame's jobs started only once the main thread stopped to wait for them (hw67: game
     * code ~45% of the main thread, its flag waits ~40-50%, one after the other). */
    case F360_HW_CHAIN:   return f360_chain_hw(0);
    default:              return 5;
    }
}

/* ---- the job workers ------------------------------------------------------------------------------------------ */
void j360_worker_init(unsigned id, unsigned hw)
{
    if (id >= WORKERS) return;
    s_w[id].thread = self_id();
    s_w[id].hw = hw;
    (void)sem_init(&s_w[id].park, 0, 0);
    set_priority(s_w[id].thread, 0);
    __atomic_store_n(&s_w[id].state, W_POOL, __ATOMIC_RELEASE);
}
/* The pool's lock held: this worker is about to park; from here on a wake may come. */
void j360_worker_parking(unsigned id) { __atomic_store_n(&s_w[id].state, W_PARKED, __ATOMIC_RELEASE); }
/* No lock held. Returns once woken, at the default priority. */
void j360_worker_park(unsigned id)
{
    set_priority(s_w[id].thread, JOB_PRIORITY);
    while (sem_wait(&s_w[id].park) != 0) { }
    set_priority(s_w[id].thread, 0);
    __atomic_store_n(&s_w[id].state, W_POOL, __ATOMIC_RELEASE);
}
/* The pool's lock held, id parked or about to be. */
void j360_worker_wake(unsigned id)
{
    s_w[id].since = now_ms32();
    __atomic_store_n(&s_w[id].state, W_WOKEN, __ATOMIC_RELEASE);
    (void)sem_post(&s_w[id].park);
}
/* Around a job, no lock held. */
void j360_worker_job(unsigned id, int begins)
{
    if (begins) {
        s_w[id].since = now_ms32();
        s_w[id].jobs++;
        __atomic_store_n(&s_w[id].state, W_JOB, __ATOMIC_RELEASE);
        set_priority(s_w[id].thread, JOB_PRIORITY);
    } else {
        set_priority(s_w[id].thread, 0);
        const uint32_t ms = now_ms32() - s_w[id].since;
        if (ms > s_w[id].worst) s_w[id].worst = ms;
        __atomic_store_n(&s_w[id].state, W_POOL, __ATOMIC_RELEASE);
    }
}
/* spu_workload.c f360_spu_job_running: runner's job enters its SPU code (1) or has left it (0). Runners that aren't pool
 * workers (a walker's own jobs, 0) have no state here. */
void j360_worker_spu(unsigned id, int in)
{
    if (id < WORKERS && s_w[id].state >= W_JOB) __atomic_store_n(&s_w[id].state, in ? W_SPU : W_AFTER, __ATOMIC_RELEASE);
}

/* For the watch record and a stall's report (f360_watch.c, cellSpurs.c jc_watch_state): each worker, its hardware thread,
 * what it is doing and for how long, its jobs and the guard's raises. */
unsigned j360_sched_text(char* to, unsigned bytes)
{
    const uint32_t now = now_ms32();
    size_t n = 0;
    if (!bytes) return 0;
    to[0] = 0;
    for (unsigned i = 0; i < WORKERS && n < bytes; i++) {
        const uint32_t st = __atomic_load_n(&s_w[i].state, __ATOMIC_ACQUIRE);
        if (st == W_NONE) continue;
        const uint32_t ms = st == W_PARKED || st == W_POOL ? 0u : now - s_w[i].since;
        n += (size_t)snprintf(to + n, bytes - n, "%s%u@%u %s %u ms n%u up%u", n ? ", " : "", i, s_w[i].hw, k_state[st],
                              (unsigned)ms, (unsigned)s_w[i].jobs, (unsigned)s_w[i].raises);
    }
    return (unsigned)(n < bytes ? n : bytes - 1);
}

/* The guard takes no lock and writes no log line: the log's lock may be held by the very worker it is there for. What it
 * did is told by j360_sched_report, from the heartbeat. */
enum { EVENTS = 12 };
static struct { uint32_t worker, state, ms; } s_event[EVENTS];
static volatile uint32_t s_events, s_guard_loops;
static void guard_loop(void)
{
    static uint32_t raised_at[WORKERS];
    for (;;) {
        usleep(GUARD_MS * 1000);
        s_guard_loops++;
        const uint32_t now = now_ms32();
        for (unsigned i = 0; i < WORKERS; i++) {
            const uint32_t st = __atomic_load_n(&s_w[i].state, __ATOMIC_ACQUIRE);
            if (st != W_WOKEN && st < W_JOB) continue;
            const uint32_t since = s_w[i].since;
            /* One only waking up holds nothing, and the others take its job: raised at 8 ms as well, the worker beside the
             * main thread took its turns more often than it had jobs (run174). */
            if ((int32_t)(now - since) < (st == W_WOKEN ? WOKEN_LATE_MS : LATE_MS)) continue;
            /* again each LATE_MS while it lasts: a worker on its way into a job may set its own priority just after */
            if ((int32_t)(raised_at[i] - since) > 0 && now - raised_at[i] < LATE_MS) continue;
            const int first = (int32_t)(raised_at[i] - since) <= 0;
            raised_at[i] = now;
            set_priority(s_w[i].thread, 0);
            if (!first) continue;
            s_w[i].raises++;
            const uint32_t e = s_events;
            if (e < EVENTS) {
                s_event[e].worker = i; s_event[e].state = st; s_event[e].ms = now - since;
                __atomic_store_n(&s_events, e + 1u, __ATOMIC_RELEASE);
            }
        }
    }
}
/* About once a second or less often, from a thread that may write to the log (cellSpurs.c cellSpurs_watch). */
void j360_sched_report(void)
{
    static uint32_t told, last, jobs_last, loops_last;
    const uint32_t now = now_ms32(), e = __atomic_load_n(&s_events, __ATOMIC_ACQUIRE);
    for (; told < e; told++)
        say("[jobguard] worker %u on hardware thread %u (%s) for %u ms: raised", (unsigned)s_event[told].worker,
            s_w[s_event[told].worker].hw, k_state[s_event[told].state], (unsigned)s_event[told].ms);
    if (now - last < REPORT_MS) return;
    last = now;
    uint32_t jobs = 0;
    char t[360];
    size_t n = 0;
    t[0] = 0;
    for (unsigned i = 0; i < WORKERS; i++) {
        if (s_w[i].state == W_NONE || n >= sizeof t) continue;
        jobs += s_w[i].jobs;
        n += (size_t)snprintf(t + n, sizeof t - n, "; %u@%u %u jobs, longest %u ms, raised %u", i, s_w[i].hw,
                              (unsigned)s_w[i].jobs, (unsigned)s_w[i].worst, (unsigned)s_w[i].raises);
        s_w[i].worst = 0;
    }
    if (jobs != jobs_last) say("[jobguard] %u rounds%s", (unsigned)(s_guard_loops - loops_last), t);
    jobs_last = jobs;
    loops_last = s_guard_loops;
}
#if defined(F360_XSDK)
static uint32_t guard_thread(void* arg)
{
    (void)arg;
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, RAISED_PRIORITY, NULL);
    f360_watch_register("job guard", 0);
    guard_loop();
    return 0;
}
#else
static void* guard_thread(void* arg)
{
    (void)arg;
    f360_thread_place(F360_HW_AUDIO);
    set_priority(self_id(), RAISED_PRIORITY);
    guard_loop();
    return NULL;
}
#endif
/* Once, before the workers are made (cellSpurs.c jc_pool_workers). */
void j360_guard_start(void)
{
    const char* e = getenv("J360_JOB_GUARD");
    s_guard = !(e && *e == '0');
    if (!s_guard) { say("[jobguard] off"); return; }
#if defined(F360_XSDK)
    HANDLE h;
    const NTSTATUS st = xsdk_thread_create_on(&h, 32u << 10, guard_thread, NULL, 4);
    if (NT_SUCCESS(st)) (void)NtClose(h);
    else say("[jobguard] no thread: 0x%08X", (unsigned)st);
#else
    if (s_first_cpu < 0) return;   /* nothing starves under Linux's own scheduling */
    pthread_t t;
    if (pthread_create(&t, NULL, guard_thread, NULL) == 0) pthread_detach(t);
#endif
}

#if !defined(F360_XSDK)
/* ---- the test host's console-like scheduling ------------------------------------------------------------------- */
static void pin(unsigned hw)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET((unsigned)s_first_cpu + hw, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) say("[sched] can't pin to CPU %u", s_first_cpu + hw);
}
/* First thing in main: the threads made from here on start with their maker's CPU and priority, as on the console. */
void j360_sched_start(void)
{
    const char* e = getenv("J360_HW_SCHED");
    if (!e || !*e) return;
    s_first_cpu = atoi(e);
    pin(0);
    const struct sched_param p = { .sched_priority = 10 };
    const int rc = pthread_setschedparam(pthread_self(), SCHED_RR, &p);
    say("[sched] console-like: hardware threads 0-5 on CPUs %d-%d, SCHED_RR: %s", s_first_cpu, s_first_cpu + 5,
        rc ? strerror(rc) : "on");
    if (rc) s_first_cpu = -1;
}
unsigned f360_thread_place_hw(unsigned role)
{
    const unsigned hw = j360_role_hw(role);
    if (s_first_cpu >= 0) pin(hw);
    return hw;
}
void f360_thread_place(unsigned role) { (void)f360_thread_place_hw(role); }
void f360_thread_move_hw(unsigned hw) { if (s_first_cpu >= 0) pin(hw); }
/* the pager's thread (j360_pager.c), as rehost_xsdk.c pgr_op_thread */
void pgr_op_thread(void)
{
    if (s_first_cpu < 0) return;
    pin(5);
    set_priority(self_id(), RAISED_PRIORITY);
}
#endif
