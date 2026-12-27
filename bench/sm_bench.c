/*
 * sm_bench - benchmark harness for the modern core
 *
 *   B1  DUAF area load time (decode, ns/area)
 *   B2  cold start: instance create + boot + lua + destroy (ms)
 *   B3  memory before/after world load (arena + heap)
 *   B4  main loop: input-line throughput through the suspenders
 *       coroutine pipeline (lines/sec, ns/line)
 *
 * Wall clock is CLOCK_MONOTONIC; on x86-64 we also report rdtsc cycles.
 *
 * Clean under: -std=c11 -pedantic -Wall -Wextra -Werror
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "sm_instance.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <stdatomic.h>
#include <unistd.h>

#if defined(__x86_64__) && defined(__GNUC__)
#include <x86intrin.h>
#define HAVE_RDTSC 1
#endif

static char WORLD[] = "/tmp/sm_bench_XXXXXX";

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

#ifdef HAVE_RDTSC
static uint64_t cycles(void)
{
    return __rdtsc();
}
#endif

/* ------------------------------------------------------------------ */
/* Author a bench world on disk (bigger than the tests: 8 areas)       */
/* ------------------------------------------------------------------ */

static diku_string_t S(const char *s)
{
    diku_string_t d;
    d.str = (char *)s;
    d.len = strlen(s);
    return d;
}

static void author_area(sm_region_t *wr, int base_vnum, int idx)
{
    area_t a;
    char name[64], file[64], path[512];
    char *src = "local x = 0\nfor i = 1, 100 do x = x + i end\n"
                "mud.say('bench ' .. tostring(x))\n";
    sm_duaf_script_t one = { (char *)"bench/verb", SM_DUAF_LANG_LUA,
                             src, strlen(src) };
    sm_duaf_scripts_t sc = { &one, 1 };
    sm_duaf_write_opts_t opts = { false, true };

    snprintf(name, sizeof(name), "Bench Area %d", idx);
    snprintf(file, sizeof(file), "bench%d.are", idx);

    memset(&a, 0, sizeof(a));
    a.name = S(name); a.filename = S(file);
    a.low_vnum = base_vnum; a.high_vnum = base_vnum + 999;
    a.format = DIKU_FMT_SMAUG;
    a.room_count = 100;
    a.rooms = calloc(100, sizeof(room_t));
    for (int i = 0; i < 100; i++) {
        a.rooms[i].vnum = base_vnum + i;
        a.rooms[i].name = S("A bench room with a reasonably long name");
        a.rooms[i].desc = S("A bench room description that is shared "
                            "across every room to exercise the string "
                            "interner during decode.");
        a.rooms[i].sector = i % 8;
        if (i > 0) {
            exit_t *x = calloc(1, sizeof(exit_t));
            x->direction = 0;
            x->to_vnum = base_vnum + i - 1;
            x->key_vnum = -1;
            a.rooms[i].exits[0] = x;
        }
    }
    a.mobile_count = 20;
    a.mobiles = calloc(20, sizeof(mobile_t));
    for (int i = 0; i < 20; i++) {
        a.mobiles[i].vnum = base_vnum + 500 + i;
        a.mobiles[i].name = S("bench mob");
        a.mobiles[i].short_desc = S("a bench mob");
        a.mobiles[i].level = 5 + i;
    }
    a.item_count = 20;
    a.items = calloc(20, sizeof(item_t));
    for (int i = 0; i < 20; i++) {
        a.items[i].vnum = base_vnum + 700 + i;
        a.items[i].name = S("bench item");
        a.items[i].short_desc = S("a bench item");
        a.items[i].cost = 10 * i;
    }

    snprintf(path, sizeof(path), "%s/bench%d.duaf", WORLD, idx);
    if (sm_duaf_write_file(wr, &a, &sc, &opts, path) != SM_DUAF_OK)
        fprintf(stderr, "bench: failed to author %s\n", path);

    for (int i = 1; i < 100; i++)
        free(a.rooms[i].exits[0]);
    free(a.rooms);
    free(a.mobiles);
    free(a.items);
}

/* ------------------------------------------------------------------ */
/* B1: DUAF decode time                                                */
/* ------------------------------------------------------------------ */

static void bench_decode(void)
{
    enum { ITERS = 200 };
    char path[512];
    uint64_t t0, dt;
#ifdef HAVE_RDTSC
    uint64_t c0;
#endif
    sm_region_t *r = sm_region_create(4u << 20, 1u << 16);

    snprintf(path, sizeof(path), "%s/bench0.duaf", WORLD);
    /* warmup */
    for (int i = 0; i < 5; i++) {
        area_t *a = NULL;
        (void)sm_duaf_read_file(r, path, &a, NULL);
    }

#ifdef HAVE_RDTSC
    c0 = cycles();
#endif
    t0 = now_ns();
    for (int i = 0; i < ITERS; i++) {
        area_t *a = NULL;
        if (sm_duaf_read_file(r, path, &a, NULL) != SM_DUAF_OK) {
            fprintf(stderr, "bench: decode failed\n");
            break;
        }
    }
    dt = now_ns() - t0;
    fflush(stdout);
    printf("B1 area load   : %8.1f us/area (100r/20m/20i)"
#ifdef HAVE_RDTSC
           "  %8llu cycles/area"
#endif
           "\n",
           (double)dt / (double)ITERS / 1000.0
#ifdef HAVE_RDTSC
           , (unsigned long long)((cycles() - c0) / ITERS)
#endif
           );
    sm_region_destroy(r);
}

/* ------------------------------------------------------------------ */
/* B2 + B3: cold start + memory                                        */
/* ------------------------------------------------------------------ */

static void bench_cold_start(void)
{
    enum { ITERS = 50 };
    uint64_t t0, dt;
    double best = 1e30;

    t0 = now_ns();
    for (int i = 0; i < ITERS; i++) {
        sm_instance_t *inst = sm_instance_create(16u << 20, 1u << 16);
        uint64_t b0 = now_ns();
        int n = sm_instance_boot_world(inst, WORLD);
        uint64_t one = now_ns() - b0;
        sm_lua_config_t lc = { NULL, NULL, 0 };
        (void)sm_instance_init_lua(inst, &lc);
        if (n <= 0)
            fprintf(stderr, "bench: boot failed\n");
        if ((double)one < best)
            best = (double)one;
        sm_instance_destroy(inst);
    }
    dt = now_ns() - t0;
    fflush(stdout);
    printf("B2 cold start  : %8.2f ms avg, %8.2f ms best "
           "(boot 8 DUAF areas, no text parsing)\n",
           (double)dt / (double)ITERS / 1e6, best / 1e6);

    /* B3: memory after one full boot */
    {
        sm_instance_t *inst = sm_instance_create(16u << 20, 1u << 16);
        sm_alloc_stats_t before, after;
        sm_instance_stats_t st;
        sm_alloc_stats(inst->region, &before);
        (void)sm_instance_boot_world(inst, WORLD);
        sm_alloc_stats(inst->region, &after);
        sm_instance_stats(inst, &st);
        fflush(stdout);
    printf("B3 memory      : world arena %llu KiB, heap live %llu B, "
               "heap peak %llu B  (%zu areas, %zu rooms)\n",
               (unsigned long long)(after.world_used / 1024u),
               (unsigned long long)after.heap_live,
               (unsigned long long)after.heap_peak,
               st.areas, st.rooms);
        sm_instance_destroy(inst);
    }
}

/* ------------------------------------------------------------------ */
/* B4: loop input throughput (headless, injected lines)                */
/* ------------------------------------------------------------------ */

typedef struct b4_t {
    sm_instance_t *inst;
    sm_loop_t *loop;
    atomic_ulong received;
    atomic_uint_fast64_t pulses;
    unsigned long target;
} b4_t;

static void b4_on_input(sm_loop_t *loop, uint32_t cid, const char *line,
                        void *user)
{
    b4_t *b = (b4_t *)user;
    (void)loop;
    (void)cid;
    (void)line;
    b->received++;
}

static void b4_on_pulse(sm_loop_t *loop, uint64_t pulse, void *user)
{
    b4_t *b = (b4_t *)user;
    b->pulses = pulse;
    if (b->received >= b->target && pulse > 0)
        sm_loop_stop(loop);
}

static void *b4_thread(void *arg)
{
    b4_t *b = (b4_t *)arg;
    /* THREAD AFFINITY RULE: init/run/shutdown on the same thread. */
    if (sm_loop_system_init(1) != 0)
        return NULL;
    (void)sm_loop_run(b->loop);
    sm_loop_system_shutdown();
    return NULL;
}

static void bench_loop(void)
{
    enum { LINES = 20000 };
    b4_t b;
    pthread_t th;
    uint64_t t0, dt;
#ifdef HAVE_RDTSC
    uint64_t c0;
#endif

    memset(&b, 0, sizeof(b));
    b.target = LINES;
    b.inst = sm_instance_create(16u << 20, 1u << 20);
    if (!b.inst || sm_instance_boot_world(b.inst, WORLD) <= 0) {
        fprintf(stderr, "bench: B4 world boot failed\n");
        return;
    }
    sm_loop_config_t cfg = {0};
    cfg.pulse_ns=1000000u; cfg.on_input=b4_on_input; cfg.on_pulse=b4_on_pulse; cfg.user=&b;
    b.loop=sm_loop_create(b.inst->region,&cfg);
    if (!b.loop) exit(1);
    if (pthread_create(&th, NULL, b4_thread, &b) != 0) {
        fprintf(stderr, "bench: B4 thread failed\n");
        sm_instance_destroy(b.inst);
        return;
    }

    /* give the loop a moment to come up, then blast lines in */
    {
        struct timespec ts = { 0, 200000000L };
        nanosleep(&ts, NULL);
    }
#ifdef HAVE_RDTSC
    c0 = cycles();
#endif
    t0 = now_ns();
    unsigned long accepted=0, rejected=0;
    while (accepted < b.target) {
        sm_loop_input_status_t status=sm_loop_inject_line(b.loop,0,"look");
        if (status==SM_LOOP_INPUT_OK) accepted++;
        else if (status==SM_LOOP_INPUT_FULL) {
            rejected++; struct timespec ts={0,1000000L}; nanosleep(&ts,NULL);
        } else { fprintf(stderr,"bench: injection failed: %d\n",status); exit(1); }
        if (now_ns()-t0>60000000000ull) exit(1);
    }
    pthread_join(th, NULL);
    dt = now_ns() - t0;

    fflush(stdout);
    printf("B4 loop cycles : %lu lines in %.1f ms  ->  %8.0f lines/sec, "
           "%6.0f ns/line"
#ifdef HAVE_RDTSC
           ", %5llu cycles/line"
#endif
           " (%llu pulses)\n",
           b.received, (double)dt / 1e6,
           (double)b.received / ((double)dt / 1e9),
           (double)dt / (double)b.received
#ifdef HAVE_RDTSC
           , (unsigned long long)((cycles() - c0) /
                                  (b.received ? b.received : 1u))
#endif
           , (unsigned long long)b.pulses);
    printf("B4 accounting  : accepted=%lu processed=%lu full=%lu\n",accepted,atomic_load(&b.received),rejected);
    sm_loop_destroy(b.loop);
    sm_instance_destroy(b.inst);
}

static void *idle_thread(void *arg)
{
    if (sm_loop_system_init(1) != 0) exit(1);
    if (sm_loop_run(arg) != 0) exit(1);
    sm_loop_system_shutdown(); return NULL;
}
static void bench_idle(void)
{
    sm_region_t *r=sm_region_create(65536,4096);
    sm_loop_config_t cfg={0};cfg.pulse_ns=60000000000ull;
    sm_loop_t *l=sm_loop_create(r,&cfg);pthread_t thread;
    if (!l || pthread_create(&thread,NULL,idle_thread,l)) exit(1);
    struct timespec settle={0,100000000L}, sample={1,0},cpu0,cpu1;
    nanosleep(&settle,NULL);
    uint64_t wall=now_ns();clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu0);
    nanosleep(&sample,NULL);clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu1);
    uint64_t duration=now_ns()-wall;
    double cpu=(double)(cpu1.tv_sec-cpu0.tv_sec)*1e9+(double)(cpu1.tv_nsec-cpu0.tv_nsec);
    uint64_t start=now_ns();sm_loop_stop(l);pthread_join(thread,NULL);
    printf("B5 idle/stop   : %.3f%% process CPU, %.3f ms shutdown (60 s pulse)\n",100.0*cpu/(double)duration,(double)(now_ns()-start)/1e6);
    sm_loop_destroy(l);sm_region_destroy(r);
}

/* ------------------------------------------------------------------ */

int main(void)
{
    if (!mkdtemp(WORLD)) return 1;
    if (!sm_alloc_system_init())
        return 1;
    {
        sm_region_t *wr = sm_region_create(16u << 20, 1u << 16);
        for (int i = 0; i < 8; i++)
            author_area(wr, 1000 * (i + 1), i);
        sm_region_destroy(wr);
    }
    printf("sm_bench: world = 8 areas x (100 rooms, 20 mobs, 20 items)\n");
    fflush(stdout);
    bench_decode();
    bench_cold_start();
    bench_loop();
    bench_idle();
    sm_alloc_system_shutdown();
    for (int i=0;i<8;i++) { char path[512]; snprintf(path,sizeof path,"%s/bench%d.duaf",WORLD,i); unlink(path); }
    rmdir(WORLD);
    return 0;
}
