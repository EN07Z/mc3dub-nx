/*
 * Core 0 function-level CPU & call-count profiler (build-time MC3_FUNC_PROF=ON).
 *
 * Uses GCC -finstrument-functions on lifted code + a 2 kHz Core-2 sampler
 * thread that only samples while Core 0 is inside active frame work
 * (between sub_004165A0 fence-wait exit and next entry).
 *
 * Zero locks between Core 0 (writes shadow stack + call table) and the
 * sampler thread (reads shadow stack, writes sample table).
 */

#ifdef MC3_FUNC_PROF

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#define NOINST __attribute__((no_instrument_function))

#define PROF_STK_MAX 512u
#define PROF_TAB_SZ  32768u
#define PROF_TAB_MSK (PROF_TAB_SZ - 1u)

extern void sub_00012000(void);

static __thread int t_is_main = 0;

/* Written only by Core 0 (main thread), read lock-free by sampler thread. */
static uintptr_t          g_stk[PROF_STK_MAX];
static volatile uint32_t  g_depth = 0;
static volatile int       g_in_work = 0;
static volatile int       g_prof_on = 0;
static volatile uint32_t  g_work_frames = 0;

/* Call-count table: written only by Core 0 while g_prof_on && g_in_work. */
static uintptr_t g_call_fn[PROF_TAB_SZ];
static uint64_t  g_call_cnt[PROF_TAB_SZ];

/* Sample table: written only by sampler thread. */
static uintptr_t g_samp_fn[PROF_TAB_SZ];
static uint32_t  g_samp_self[PROF_TAB_SZ];
static uint32_t  g_samp_incl[PROF_TAB_SZ];
static uint32_t  g_total_samples = 0;

static NOINST uint32_t tab_hash(uintptr_t k)
{
    uint64_t x = (uint64_t)k >> 2;
    x ^= x >> 17;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 31;
    return (uint32_t)x & PROF_TAB_MSK;
}

static NOINST void samp_add(uintptr_t fn, int is_self)
{
    uint32_t i = tab_hash(fn);
    for (uint32_t n = 0; n < 128u; n++) {
        uint32_t s = (i + n) & PROF_TAB_MSK;
        uintptr_t cur = g_samp_fn[s];
        if (cur == fn) {
            if (is_self) g_samp_self[s]++;
            else         g_samp_incl[s]++;
            return;
        }
        if (cur == 0) {
            g_samp_fn[s] = fn;
            if (is_self) g_samp_self[s] = 1;
            else         g_samp_incl[s] = 1;
            return;
        }
    }
}

static NOINST uint64_t call_lookup(uintptr_t fn)
{
    uint32_t i = tab_hash(fn);
    for (uint32_t n = 0; n < 128u; n++) {
        uint32_t s = (i + n) & PROF_TAB_MSK;
        uintptr_t cur = g_call_fn[s];
        if (cur == fn) return g_call_cnt[s];
        if (cur == 0)  return 0;
    }
    return 0;
}

static NOINST uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

#ifndef MC3_SD_DIR
#  define MC3_SD_DIR "mc3remix-nx"
#endif

static NOINST void dump_profile(const char *tag, uint32_t frames)
{
    uintptr_t base = (uintptr_t)&sub_00012000;
    FILE *fp = fopen("sdmc:/switch/" MC3_SD_DIR "/mc3_prof.txt", "w");
    if (!fp) fp = stderr;
    fprintf(fp, "# MC3 Core0 Function Profile (%s)\n", tag);
    fprintf(fp, "BASE_SUB_00012000=0x%llx\n", (unsigned long long)base);
    fprintf(fp, "TOTAL_SAMPLES=%u FRAMES=%u\n", g_total_samples, frames);
    fprintf(fp, "# offset_from_00012000 self_hits incl_hits calls\n");

    /* Emit every function that appeared in either sample table or call table. */
    for (uint32_t i = 0; i < PROF_TAB_SZ; i++) {
        uintptr_t fn = g_samp_fn[i];
        if (!fn) continue;
        int64_t off = (int64_t)fn - (int64_t)base;
        uint64_t c = call_lookup(fn);
        fprintf(fp, "%lld %u %u %llu\n",
                (long long)off, g_samp_self[i], g_samp_incl[i],
                (unsigned long long)c);
    }
    /* Also emit call-only functions (calls >= 500) that weren't hit by sampler. */
    for (uint32_t i = 0; i < PROF_TAB_SZ; i++) {
        uintptr_t fn = g_call_fn[i];
        if (!fn || g_call_cnt[i] < 500ull) continue;
        /* Check if already in sample table. */
        uint32_t h = tab_hash(fn);
        int found = 0;
        for (uint32_t n = 0; n < 128u; n++) {
            uint32_t s = (h + n) & PROF_TAB_MSK;
            if (g_samp_fn[s] == fn) { found = 1; break; }
            if (g_samp_fn[s] == 0) break;
        }
        if (!found) {
            int64_t off = (int64_t)fn - (int64_t)base;
            fprintf(fp, "%lld 0 0 %llu\n",
                    (long long)off, (unsigned long long)g_call_cnt[i]);
        }
    }
    fflush(fp);
    if (fp != stderr) fclose(fp);
    fprintf(stderr, "[PROF] dumped %s: samples=%u frames=%u -> mc3_prof.txt\n",
            tag, g_total_samples, frames);
}

#ifdef __SWITCH__
static Thread g_prof_thr;
static int g_prof_started = 0;

static NOINST void prof_sampler_thread(void *arg)
{
    (void)arg;
    uint64_t t0 = now_ns();
    int armed = 0;
    uint32_t start_frames = 0;
    uint64_t last_dump = 0;
    uintptr_t snap[PROF_STK_MAX];

    for (;;) {
        svcSleepThread(500000); /* 2 kHz */
        uint64_t now = now_ns();
        uint64_t elapsed_s = (now - t0) / 1000000000ull;

        /* Arm racing profile once in gameplay (195s in 720p automated race). */
        if (!armed && elapsed_s >= 195ull) {
            memset(g_samp_fn, 0, sizeof(g_samp_fn));
            memset(g_samp_self, 0, sizeof(g_samp_self));
            memset(g_samp_incl, 0, sizeof(g_samp_incl));
            g_total_samples = 0;
            start_frames = g_work_frames;
            g_prof_on = 1;
            armed = 1;
            last_dump = now;
            fprintf(stderr, "[PROF] ARMED at %llus (frames=%u)\n",
                    (unsigned long long)elapsed_s, start_frames);
            continue;
        }
        if (!armed) continue;

        if (g_in_work) {
            uint32_t d = g_depth;
            if (d > PROF_STK_MAX) d = PROF_STK_MAX;
            if (d > 0) {
                for (uint32_t i = 0; i < d; i++)
                    snap[i] = g_stk[i];
                g_total_samples++;
                samp_add(snap[d - 1], 1);
                /* Deduplicate inclusive hits along the stack. */
                for (uint32_t i = 0; i < d; i++) {
                    uintptr_t f = snap[i];
                    if (!f) continue;
                    int dup = 0;
                    for (uint32_t j = 0; j < i; j++) {
                        if (snap[j] == f) { dup = 1; break; }
                    }
                    if (!dup) samp_add(f, 0);
                }
            }
        }

        if (now - last_dump >= 10000000000ull) {
            char tag[32];
            snprintf(tag, sizeof(tag), "t=%llus", (unsigned long long)elapsed_s);
            dump_profile(tag, g_work_frames - start_frames);
            last_dump = now;
        }
    }
}
#endif

NOINST void mc3_prof_work_end(int is_main)
{
    if (!is_main) return;
    if (!t_is_main) {
        t_is_main = 1;
#ifdef __SWITCH__
        if (!g_prof_started) {
            g_prof_started = 1;
            Result rc = threadCreate(&g_prof_thr, prof_sampler_thread, NULL, NULL, 65536, 0x2C, 2);
            if (R_FAILED(rc))
                rc = threadCreate(&g_prof_thr, prof_sampler_thread, NULL, NULL, 65536, 0x3B, -2);
            if (R_SUCCEEDED(rc)) {
                rc = threadStart(&g_prof_thr);
                fprintf(stderr, "[PROF] sampler thread started (rc=0x%x)\n", rc);
            } else {
                fprintf(stderr, "[PROF] sampler threadCreate failed: 0x%x\n", rc);
            }
        }
#endif
    }
    g_in_work = 0;
}

NOINST void mc3_prof_work_start(int is_main)
{
    if (!is_main) return;
    g_work_frames++;
    g_in_work = 1;
}

NOINST void __cyg_profile_func_enter(void *this_fn, void *call_site)
{
    (void)call_site;
    if (!t_is_main) return;
    uint32_t d = g_depth;
    if (d < PROF_STK_MAX)
        g_stk[d] = (uintptr_t)this_fn;
    g_depth = d + 1u;
    if (g_in_work && g_prof_on) {
        uintptr_t k = (uintptr_t)this_fn;
        uint32_t i = tab_hash(k);
        for (uint32_t n = 0; n < 32u; n++) {
            uint32_t s = (i + n) & PROF_TAB_MSK;
            uintptr_t cur = g_call_fn[s];
            if (cur == k) { g_call_cnt[s]++; break; }
            if (cur == 0) { g_call_fn[s] = k; g_call_cnt[s] = 1; break; }
        }
    }
}

NOINST void __cyg_profile_func_exit(void *this_fn, void *call_site)
{
    (void)this_fn; (void)call_site;
    if (!t_is_main) return;
    uint32_t d = g_depth;
    if (d > 0u) g_depth = d - 1u;
}

#endif /* MC3_FUNC_PROF */
