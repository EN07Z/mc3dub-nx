/*
 * switch_saltynx.c -- SaltyNX overlay & ReverseNX-RT support for Switch (.nro).
 *
 * C11 port of StevensND/nfsmw-nx extras/saltynx-template/switch_saltynx.cpp
 * (GPL-3.0). SaltyNX never injects plugins into homebrew .nro processes, so
 * this file connects to the SaltySD port once, maps its shared 4 KiB page, and
 * writes the 174-byte NX-FPS block ("SPF") and 9-byte ReverseNX-RT block
 * ("NXRT") directly.
 *
 * Credits: MasaGratoR (SaltyNX, Status-Monitor-Overlay, ReverseNX-RT),
 *          StevensND (nfsmw-nx homebrew template & docs/console-overlays.md).
 */
#include "switch_saltynx.h"

#include <switch.h>

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define SNX_MAGIC_FPS        0x00465053u  /* "SPF" */
#define SNX_MAGIC_REVERSE_NX 0x5452584Eu  /* "NXRT" little-endian */
#define SNX_SHARED_SIZE      0x1000u

typedef struct {
    uint16_t width;
    uint16_t height;
    uint16_t calls;
} __attribute__((packed)) SnxResCalls;

/* SaltyNX struct NxFpsSharedBlock (must be exactly 174 bytes). */
typedef struct {
    uint32_t    magic;
    uint8_t     fps;
    float       fps_average;
    bool        plugin_active;
    uint8_t     fps_locked;
    uint8_t     fps_mode;
    uint8_t     zero_sync;
    uint8_t     patch_applied;
    uint8_t     api;
    uint32_t    ticks[10];
    uint8_t     buffers;
    uint8_t     set_buffers;
    uint8_t     active_buffers;
    uint8_t     set_active_buffers;
    uint8_t     display_sync;
    SnxResCalls render[8];
    SnxResCalls viewport[8];
    bool        force_original_refresh_rate;
    bool        dont_force_60_in_docked;
    bool        force_suspend;
    uint8_t     current_refresh_rate;
    float       read_speed_per_second;
    uint8_t     fps_locked_docked;
    uint64_t    frame_number;
    int8_t      expected_set_buffers;
} __attribute__((packed)) SnxFpsBlock;

_Static_assert(sizeof(SnxFpsBlock) == 174, "Status Monitor Overlay expects 174 bytes");

/* ReverseNX-RT struct Shared (must be exactly 9 bytes). */
typedef struct {
    uint32_t magic;
    bool     docked;
    bool     controlled_by_system;
    bool     plugin_active;
    uint8_t  resolutions;
    bool     ddr_used;
} __attribute__((packed)) SnxReverseBlock;

_Static_assert(sizeof(SnxReverseBlock) == 9, "ReverseNX-RT uses 9 bytes");

static SharedMemory                 g_memory;
static bool                         g_mapped = false;
static uint8_t                     *g_base = NULL;
static size_t                       g_bytes = 0;
static _Atomic(SnxFpsBlock *)       g_fps = NULL;
static _Atomic(SnxReverseBlock *)   g_reverse = NULL;
static _Atomic int                  g_enabled = 1;
static uint64_t                     g_prev_tick = 0;
static unsigned                     g_tick_pos = 0;
static uint64_t                     g_frames = 0;
static int                          g_attempts = 0;
static uint32_t                     g_update_calls = 0;

static uint8_t  g_last_fps = 0;
static float    g_last_avg = 0.0f;
static uint16_t g_last_w = 0;
static uint16_t g_last_h = 0;
static uint64_t g_last_frames = 0;

static uint64_t g_first_attempt_tick = 0;
static bool     g_warned_published = false;
static bool     g_warned_connection = false;
static bool     g_warned_block = false;
static bool     g_warned_no_room = false;
static bool     g_warned_reverse = false;
static bool     g_warned_no_memory = false;

static void snx_warn(const char *text)
{
    fprintf(stderr, "%s\n", text);
}

static void snx_warn_num(const char *text, long long num)
{
    fprintf(stderr, "%s 0x%llX (%lld)\n", text, (unsigned long long)num, num);
}

static void snx_warn_pair(const char *text, long long a, long long b)
{
    fprintf(stderr, "%s %lld / %lld\n", text, a, b);
}

static Result snx_reserve_memory(Service *s, uint64_t size, uint64_t *offset)
{
    return serviceDispatchInOut(s, 6, size, *offset, .in_send_pid = true);
}

static Result snx_get_memory_handle(Service *s, Handle *out)
{
    return serviceDispatch(s, 7,
                           .in_send_pid = true,
                           .out_handle_attrs = { SfOutHandleAttr_HipcCopy },
                           .out_handles = out);
}

static Result snx_end_session(Service *s)
{
    const uint64_t zero = 0;
    return serviceDispatchIn(s, 0, zero, .in_send_pid = true);
}

static void *snx_find_magic_in(uint8_t *base, size_t bytes, uint32_t magic)
{
    size_t offset;
    if (!base)
        return NULL;
    for (offset = 0; offset + sizeof(uint32_t) <= bytes; offset += 4) {
        uint32_t val = 0;
        memcpy(&val, base + offset, sizeof(val));
        if (val == magic)
            return base + offset;
    }
    return NULL;
}

static void *snx_find_magic(uint32_t magic)
{
    return snx_find_magic_in(g_base, g_bytes, magic);
}

static bool snx_is_valid(const SnxFpsBlock *block)
{
    return block != NULL && block->magic == SNX_MAGIC_FPS;
}

static void snx_seed_block(SnxFpsBlock *block)
{
    unsigned i;
    block->plugin_active = true;
    block->api = (uint8_t)SALTYNX_API;
    block->fps = g_last_fps;
    block->fps_average = g_last_avg;
    block->frame_number = g_last_frames;
    if (g_last_w && g_last_h) {
        uint16_t count = g_last_fps ? (uint16_t)g_last_fps : (uint16_t)1;
        SnxResCalls r = { g_last_w, g_last_h, count };
        block->render[0] = r;
        block->viewport[0] = r;
    }
    if (g_last_fps != 0 && block->ticks[0] == 0) {
        uint32_t per_frame = (uint32_t)(armGetSystemTickFreq() / g_last_fps);
        for (i = 0; i < 10; i++)
            block->ticks[i] = per_frame;
    }
}

static void snx_warn_published(const SnxFpsBlock *block)
{
    uint64_t freq;
    double seconds;
    unsigned offset;
    if (g_warned_published)
        return;
    g_warned_published = true;
    freq = armGetSystemTickFreq();
    seconds = freq ? (double)(armGetSystemTick() - g_first_attempt_tick) / (double)freq : 0.0;
    offset = g_base ? (unsigned)((const uint8_t *)block - g_base) : 0u;
    fprintf(stderr, "[saltynx] PUBLISHED %.2f s after startup: FPS=%u RES=%ux%u at offset 0x%X\n",
            seconds, (unsigned)g_last_fps, (unsigned)g_last_w, (unsigned)g_last_h, offset);
}

static bool snx_attach(void)
{
    SnxFpsBlock *block = (SnxFpsBlock *)snx_find_magic(SNX_MAGIC_FPS);
    if (block) {
        atomic_store_explicit(&g_fps, block, memory_order_release);
        snx_seed_block(block);
        snx_warn_published(block);
    }
    if (!atomic_load_explicit(&g_reverse, memory_order_acquire)) {
        SnxReverseBlock *rev = (SnxReverseBlock *)snx_find_magic(SNX_MAGIC_REVERSE_NX);
        if (rev)
            atomic_store_explicit(&g_reverse, rev, memory_order_release);
    }
    return block != NULL;
}

static bool snx_find_own_shmem(void)
{
    uint64_t addr = 0;
    int regions;
    for (regions = 0; regions < 4096; regions++) {
        MemoryInfo info;
        u32 pages = 0;
        uint64_t next;
        memset(&info, 0, sizeof(info));
        if (R_FAILED(svcQueryMemory(&info, &pages, addr)) || info.size == 0)
            return false;
        if (info.type == MemType_SharedMem && (info.perm & Perm_R) != 0 && info.size >= SNX_SHARED_SIZE) {
            uint8_t *base = (uint8_t *)(uintptr_t)info.addr;
            size_t bytes = (size_t)info.size < 0x10000u ? (size_t)info.size : 0x10000u;
            if (snx_find_magic_in(base, bytes, SNX_MAGIC_FPS) ||
                snx_find_magic_in(base, bytes, SNX_MAGIC_REVERSE_NX)) {
                g_base = base;
                g_bytes = bytes;
                return true;
            }
        }
        next = info.addr + info.size;
        if (next <= addr)
            return false;
        addr = next;
    }
    return false;
}

static Handle snx_open_res_limit(void)
{
    u64 raw = 0;
    if (R_SUCCEEDED(svcGetInfo(&raw, InfoType_ResourceLimit, INVALID_HANDLE, 0)))
        return (Handle)raw;
    if (R_SUCCEEDED(svcGetInfo(&raw, InfoType_ResourceLimit, CUR_PROCESS_HANDLE, 0)))
        return (Handle)raw;
    return INVALID_HANDLE;
}

static bool snx_room_for_session(Handle limit)
{
    s64 used = 0, max = 0;
    if (R_FAILED(svcGetResourceLimitCurrentValue(&used, limit, LimitableResource_Sessions)) ||
        R_FAILED(svcGetResourceLimitLimitValue(&max, limit, LimitableResource_Sessions)))
        return true;
    return used < max;
}

static void snx_diagnose(Result rc_saltysd)
{
    static const char *const kBoth[2] = { "InjectServ", "SaltySD" };
    u64 title = 0;
    Handle ctrl = INVALID_HANDLE;
    Handle limit;
    int i;

    if (rc_saltysd == 0)
        snx_warn("[saltynx] not tried: no room for another port session");
    else
        snx_warn_num("[saltynx] cannot connect to SaltyNX ports. Last error", rc_saltysd);

    if (R_SUCCEEDED(svcGetInfo(&title, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)))
        fprintf(stderr, "[saltynx] title ID: %016llX\n", (unsigned long long)title);

    for (i = 0; i < 2; i++) {
        Handle h = INVALID_HANDLE;
        Result rc = svcConnectToNamedPort(&h, kBoth[i]);
        if (R_SUCCEEDED(rc)) {
            svcCloseHandle(h);
            fprintf(stderr, "[saltynx] port %s: connects\n", kBoth[i]);
        } else {
            fprintf(stderr, "[saltynx] port %s: error 0x%X\n", kBoth[i], rc);
        }
    }

    if (R_SUCCEEDED(svcConnectToNamedPort(&ctrl, "sm:"))) {
        svcCloseHandle(ctrl);
        snx_warn("[saltynx] check: 'sm:' connects (limit is SaltyNX port's)");
    } else {
        snx_warn("[saltynx] check: 'sm:' also fails (session limit is ours)");
    }

    limit = snx_open_res_limit();
    if (limit != INVALID_HANDLE) {
        s64 used = 0, max = 0;
        if (R_SUCCEEDED(svcGetResourceLimitCurrentValue(&used, limit, LimitableResource_Sessions)) &&
            R_SUCCEEDED(svcGetResourceLimitLimitValue(&max, limit, LimitableResource_Sessions)))
            snx_warn_pair("[saltynx] sessions used / limit:", (long long)used, (long long)max);
        svcCloseHandle(limit);
    }
}

static bool snx_make_room(bool *sm_released, bool allow_release_sm)
{
    Handle limit;
    bool room;
    *sm_released = false;
    limit = snx_open_res_limit();
    if (limit == INVALID_HANDLE)
        return true;
    room = snx_room_for_session(limit);

    if (!room && envIsSyscallHinted(0x7E)) {
        s64 max = 0;
        svcGetResourceLimitLimitValue(&max, limit, LimitableResource_Sessions);
        if (R_SUCCEEDED(svcSetResourceLimitLimitValue(limit, LimitableResource_Sessions, (u64)(max + 4)))) {
            room = snx_room_for_session(limit);
            snx_warn_pair("[saltynx] raised session limit:", (long long)max, (long long)(max + 4));
        }
    }

    if (!room && allow_release_sm) {
        smExit();
        if (snx_room_for_session(limit)) {
            *sm_released = true;
            room = true;
            snx_warn("[saltynx] temporarily released 'sm:' for SaltyNX IPC");
        } else {
            smInitialize();
        }
    }

    svcCloseHandle(limit);
    return room;
}

void saltynx_init(void)
{
    static const char *const kPorts[2] = { "SaltySD", "InjectServ" };
    SnxFpsBlock *current;
    SnxFpsBlock *existing;
    SnxReverseBlock *reverse;
    bool sm_released = false;
    bool allow_release_sm;
    bool has_room;
    int passes, i, p;
    bool done = false;
    uint64_t offset = 0, offset_nx = 0;
    bool reserved = false, reserved_nx = false;
    Result rc_port = 0, rc_handle = 0;
    const char *conn_name = NULL;

    if (!atomic_load_explicit(&g_enabled, memory_order_relaxed))
        return;
    if (g_first_attempt_tick == 0)
        g_first_attempt_tick = armGetSystemTick();

    current = atomic_load_explicit(&g_fps, memory_order_acquire);
    if (!snx_is_valid(current))
        atomic_store_explicit(&g_fps, NULL, memory_order_release);
    else if (atomic_load_explicit(&g_reverse, memory_order_acquire) != NULL)
        return;

    if (g_mapped && snx_attach())
        return;

    allow_release_sm = (g_attempts >= 3) && (g_attempts < 15 || (g_attempts % 60) == 0);
    has_room = snx_make_room(&sm_released, allow_release_sm);
    passes = sm_released ? 1 : (g_attempts == 0 ? 10 : 2);

    for (i = 0; i < passes && !done && has_room; i++) {
        for (p = 0; p < 2; p++) {
            Handle port = INVALID_HANDLE;
            Service svc;
            bool have_page;
            rc_port = svcConnectToNamedPort(&port, kPorts[p]);
            if (R_FAILED(rc_port))
                continue;
            memset(&svc, 0, sizeof(svc));
            svc.session = port;

            have_page = g_mapped;
            if (!have_page) {
                Handle mem_h = INVALID_HANDLE;
                rc_handle = snx_get_memory_handle(&svc, &mem_h);
                if (R_SUCCEEDED(rc_handle)) {
                    shmemLoadRemote(&g_memory, mem_h, SNX_SHARED_SIZE, Perm_Rw);
                    if (R_SUCCEEDED(shmemMap(&g_memory))) {
                        g_base = (uint8_t *)shmemGetAddr(&g_memory);
                        g_bytes = SNX_SHARED_SIZE;
                        g_mapped = true;
                        have_page = true;
                    }
                }
            }
            if (have_page) {
                done = true;
                conn_name = kPorts[p];
                if (!snx_find_magic(SNX_MAGIC_FPS))
                    reserved = R_SUCCEEDED(snx_reserve_memory(&svc, sizeof(SnxFpsBlock), &offset));
                if (!snx_find_magic(SNX_MAGIC_REVERSE_NX))
                    reserved_nx = R_SUCCEEDED(snx_reserve_memory(&svc, sizeof(SnxReverseBlock), &offset_nx));
            }
            snx_end_session(&svc);
            svcCloseHandle(port);
            if (done)
                break;
        }
        if (!done)
            svcSleepThread(10 * 1000 * 1000);
    }

    if (sm_released)
        smInitialize();

    if (conn_name && !g_warned_connection) {
        g_warned_connection = true;
        fprintf(stderr, "[saltynx] connected through %s\n", conn_name);
    }
    if (!g_mapped) {
        if (R_FAILED(rc_handle) && !g_warned_no_memory) {
            g_warned_no_memory = true;
            snx_warn_num("[saltynx] port connected but did not return shared memory; error", rc_handle);
        }
        if (!snx_find_own_shmem()) {
            g_attempts++;
            if (g_attempts == 1 || g_attempts == 5 || g_attempts == 30)
                snx_diagnose(rc_port);
            else if (g_attempts % 600 == 0)
                snx_warn_num("[saltynx] still retrying without success. Error", rc_port);
            return;
        }
        g_mapped = true;
        snx_warn("[saltynx] found SaltyNX shared memory already mapped");
    }

    existing = (SnxFpsBlock *)snx_find_magic(SNX_MAGIC_FPS);
    if (existing) {
        atomic_store_explicit(&g_fps, existing, memory_order_release);
        if (!g_warned_block) {
            g_warned_block = true;
            snx_warn("[saltynx] FPS block already present: reusing");
        }
    } else if (reserved) {
        SnxFpsBlock *block = (SnxFpsBlock *)(g_base + offset);
        memset(block, 0, sizeof(*block));
        block->magic = SNX_MAGIC_FPS;
        atomic_store_explicit(&g_fps, block, memory_order_release);
        snx_warn_num("[saltynx] FPS block created at offset", (long long)offset);
    } else if (!g_warned_no_room) {
        g_warned_no_room = true;
        snx_warn("[saltynx] no room for FPS block; retrying");
    }

    {
        SnxFpsBlock *block = atomic_load_explicit(&g_fps, memory_order_acquire);
        if (block) {
            snx_seed_block(block);
            snx_warn_published(block);
            g_attempts = 0;
        } else {
            g_attempts++;
        }
    }

    reverse = (SnxReverseBlock *)snx_find_magic(SNX_MAGIC_REVERSE_NX);
    if (!reverse && reserved_nx) {
        reverse = (SnxReverseBlock *)(g_base + offset_nx);
        memset(reverse, 0, sizeof(*reverse));
        reverse->magic = SNX_MAGIC_REVERSE_NX;
        reverse->controlled_by_system = true;
        snx_warn_num("[saltynx] ReverseNX-RT block created at offset", (long long)offset_nx);
    } else if (!g_warned_reverse) {
        g_warned_reverse = true;
        snx_warn(reverse ? "[saltynx] ReverseNX-RT block already present" : "[saltynx] no room for ReverseNX-RT block");
    }
    if (reverse)
        atomic_store_explicit(&g_reverse, reverse, memory_order_release);
}

void saltynx_update(double fps_last_second, double fps_average,
                    uint32_t width, uint32_t height, uint64_t frames)
{
    double clamped = fps_last_second < 0.0 ? 0.0 : (fps_last_second > 255.0 ? 255.0 : fps_last_second);
    SnxFpsBlock *block;

    g_last_fps = (uint8_t)(clamped + 0.5);
    g_last_avg = (float)fps_average;
    if (width && height) {
        g_last_w = (uint16_t)width;
        g_last_h = (uint16_t)height;
    }
    g_last_frames = frames;

    block = atomic_load_explicit(&g_fps, memory_order_acquire);
    if (!atomic_load_explicit(&g_enabled, memory_order_relaxed)) {
        if (block) {
            block->plugin_active = false;
            atomic_store_explicit(&g_fps, NULL, memory_order_release);
        }
        return;
    }
    if (!snx_is_valid(block)) {
        g_update_calls++;
        /* Retry immediately for the first 5 s, then back off to once every 30 s
         * so non-SaltyNX consoles/emulators avoid repeated port-lookup spam. */
        if (g_attempts < 5 || (g_update_calls % 30u) == 0u)
            saltynx_init();
        block = atomic_load_explicit(&g_fps, memory_order_acquire);
    }
    if (block)
        snx_seed_block(block);
}

void saltynx_heartbeat(uint32_t width, uint32_t height)
{
    static const SnxFpsBlock *last_seen = NULL;
    SnxFpsBlock *block = atomic_load_explicit(&g_fps, memory_order_acquire);
    uint64_t now;

    if (!snx_is_valid(block)) {
        if (block)
            atomic_store_explicit(&g_fps, NULL, memory_order_release);
        return;
    }
    block->plugin_active = true;
    block->api = (uint8_t)SALTYNX_API;

    if (last_seen != block) {
        last_seen = block;
        g_prev_tick = 0;
    }

    now = armGetSystemTick();
    if (g_prev_tick != 0) {
        uint64_t delta = now - g_prev_tick;
        block->ticks[g_tick_pos] = (uint32_t)(delta > 0xFFFFFFFFull ? 0xFFFFFFFFull : delta);
        g_tick_pos = (g_tick_pos + 1u) % 10u;
        g_frames++;
        block->frame_number = g_frames;
    }
    g_prev_tick = now;

    if (width && height) {
        uint16_t count = block->fps ? (uint16_t)block->fps : (uint16_t)1;
        SnxResCalls r = { (uint16_t)width, (uint16_t)height, count };
        block->render[0] = r;
        block->viewport[0] = r;
    }
}

void saltynx_set_enabled(int enabled)
{
    atomic_store_explicit(&g_enabled, enabled ? 1 : 0, memory_order_relaxed);
}

int saltynx_is_docked(int real_docked)
{
    SnxReverseBlock *rev = atomic_load_explicit(&g_reverse, memory_order_acquire);
    if (!rev)
        return real_docked;
    rev->plugin_active = true;
    if (rev->controlled_by_system) {
        rev->docked = (real_docked != 0);
        return real_docked;
    }
    return rev->docked ? 1 : 0;
}

SaltyNxReverseState saltynx_get_reverse_state(void)
{
    SaltyNxReverseState st = { 0, 0, 0, 0 };
    const SnxReverseBlock *rev = atomic_load_explicit(&g_reverse, memory_order_acquire);
    if (!rev)
        return st;
    st.present = 1;
    st.docked = rev->docked ? 1 : 0;
    st.controlled_by_system = rev->controlled_by_system ? 1 : 0;
    st.game_asked = rev->plugin_active ? 1 : 0;
    return st;
}
