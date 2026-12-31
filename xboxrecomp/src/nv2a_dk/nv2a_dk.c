/*
 * nv2a_dk.c -- Native Deko3D renderer for Midnight Club 3 (Nintendo Switch).
 *
 * Replaces nv2a_gl (Mesa/Nouveau + EGL/SDL2) with direct Deko3D C API command
 * recording and precompiled DKSH Maxwell shaders loaded from mc3dub.dkpk.
 *
 * Architecture & rules:
 *   - Deko3D C API only; zero Mesa, EGL, GL or drm_nouveau dependencies.
 *   - Precompiled DKSH shaders only (no runtime GLSL/SPIR-V compilation).
 *   - Large DkMemBlock pools: code (last 1 KiB reserved), descriptors,
 *     triple-buffered command buffers, triple-buffered upload ring, images.
 *   - 256-byte UBO alignment; UBOs streamed via upload ring (zero mid-frame WFI).
 *   - OriginUpperLeft + DepthZeroToOne; NWindow transform=0, non-compressed swapchain.
 *   - Features: render scale/square pixels/small_scale, per-zeta Z24S8, DXT + mips,
 *     static & dynamic 6-face cubemaps, O(1) texture/shader/sampler/vcache caches,
 *     full GPU state shadow dedup, SET_CLEAR_RECT, color_to_depth, cached zconv,
 *     rt_edge_fill, signed-blend two-pass, 2D blits, movie YUV upscale,
 *     FXAA/CAS sharpen/4:3 fill/fill_steady/edge_trim, SaltyNX, MC3_PERF CPU profiler.
 *
 * Credits: Renut / masterspike52 (Deko3D architecture reference),
 *          devkitPro / fincs (deko3d & uam), sp00nznet (xboxrecomp),
 *          EN07Z (mc3remix-nx), antoxa2584x (nfsu2-sw),
 *          ip-xc (thug2-nx), SantiBros (SpiderMan2-2004-NX), nx-mod (haloce-nx),
 *          MasaGratoR (SaltyNX), StevensND (nfsmw-nx SaltyNX template).
 */
#include "nv2a_dk.h"

#include <deko3d.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <time.h>

#include "dk_pack.h"
#include "dk_shader.h"
#include "dk_state.h"
#include "dk_surf.h"
#include "dk_tex.h"
#include "gl_psh.h"
#include "gl_vsh.h"
#include "nv2a_backend.h"
#include "nv2a_present.h"

extern void saltynx_heartbeat(uint32_t width, uint32_t height);
extern void saltynx_update(double fps_last_second, double fps_average,
                           uint32_t width, uint32_t height, uint64_t frames);
extern int  saltynx_is_docked(int real_docked);
extern int  nv2a_exec_busy_percent(void);

#ifndef XBOXRECOMP_APP_NAME
#  define XBOXRECOMP_APP_NAME "mc3remix-nx"
#endif

/* ── Pool sizes (Switch 4 GiB title-takeover budget) ───────────────── */
#define DK_FRAMES           3u
#define DK_CODE_MEM_SZ      (16u << 20)   /* 16 MiB shader code block */
#define DK_DESC_MEM_SZ      (256u << 10)  /* 256 KiB image+sampler descriptor sets */
#define DK_CMD_MEM_SZ       (24u << 20)   /* 24 MiB command memory (8 MiB / frame) */
#define DK_UPLOAD_MEM_SZ    (72u << 20)   /* 72 MiB streaming/staging ring (24 MiB / slot) */
#define DK_SVBO_BANKS       2u
#define DK_SVBO_BANK_SZ     (16u << 20)   /* 16 MiB per ping-pong static VBO bank */
#define DK_SVBO_MEM_SZ      (DK_SVBO_BANKS * DK_SVBO_BANK_SZ) /* 32 MiB zero-stall dual-bank SVBO */
#define DK_SVBO_SLOTS       4096u
#define DK_SVBO_DYN_SLOTS   2048u         /* persistent dynamic-VB memory across bank flips */
#define DK_IMG_POOL_SZ      (192u << 20)  /* 192 MiB GPU image pool */
#define DK_FB_HANDHELD_W    1280u
#define DK_FB_HANDHELD_H    720u
#define DK_FB_DOCKED_W      1920u
#define DK_FB_DOCKED_H      1080u
#define DK_SCALE_HANDHELD   1.5f          /* 480 * 1.5  = 720p (1280x720 active with square) */
#define DK_SCALE_DOCKED     2.25f         /* 480 * 2.25 = 1080p (1920x1080 active with square) */
#define DK_PUSH_CHUNK       1024u
/* deko3d 0.5.0 dkCmdBufBindVtxBuffers reserves 5 words/buf and writes 6;
 * leaving 256 B slack per slice avoids writing past piece end (thug2-nx). */
#define DK_CMD_SLACK        256u
#define DK_CMD_PIECE        (64u << 10)
#define DK_MAX_CMD_OVERFLOW 16u

#define DK_VCACHE_SZ        1024u
#define DK_VSC_CACHE_SZ     16u
#define DK_VP_CACHE_SZ      32u
#define DK_FS_CACHE_SZ      128u
#define DK_MAX_CUBES        4u

typedef struct {
    uint32_t   magic, xform, vp_start, slots;
    Nv2aPshKey pk;
    uint32_t   prog[136][4];
} DkProgRec;

/* Dynamic 6-face cubemap assembled from rendered faces (e.g. car reflections). */
typedef struct {
    uint32_t    va, w, h, face, size;
    uint32_t    img_off, img_bytes;
    uint32_t    desc_id;
    uint32_t    used;
    DkSurf     *src[6];
    uint32_t    gen[6];
    DkImage     img;
    DkImageView view;
} DkCube;

/* ── Global renderer state ─────────────────────────────────────────── */
static struct {
    int            inited;
    int            failed;

    DkDevice       dev;
    DkQueue        queue;
    DkCmdBuf       cb;
    DkMemBlock     code_mem;
    DkMemBlock     desc_mem;
    DkMemBlock     cmd_mem;
    DkUploadRing   upload;
    DkImgPool      img_pool;
    DkTexCache    *tex;
    DkShaderCache *sh;
    DkSurfCache    surf;

    DkSwapchain    swapchain;
    DkImage        fb_imgs[DK_FRAMES];
    DkImageView    fb_views[DK_FRAMES];
    uint32_t       fb_off[DK_FRAMES];
    uint32_t       fb_bytes[DK_FRAMES];
    uint32_t       fb_w, fb_h;
    int            docked;
    int            scale_auto;
    int            swap_interval_auto;
    uint32_t       swap_interval;
    volatile uint32_t want_swap_interval;
    uint32_t       flip_vb1_streak;
    uint32_t       flip_vb2_streak;
    DkFence        frame_fences[DK_FRAMES];
    uint32_t       slot;
    uint32_t       frame_id;
    int            cmd_open;
    uint32_t       sub_draws;
    uint32_t       cmd_used[DK_FRAMES];
    DkMemBlock     cmd_overflow[DK_FRAMES][DK_MAX_CMD_OVERFLOW];
    uint32_t       cmd_overflow_sz[DK_FRAMES][DK_MAX_CMD_OVERFLOW];
    uint32_t       cmd_overflow_used[DK_FRAMES];

    /* Barrier/cache tracking (SpiderMan2 dk_gl.cpp + thug2-nx dk_core.cpp). */
    int            pending_render;
    int            pending_transfer;
    uint32_t       img_sync_seq;    /* surf.seq at last DkInvalidateFlags_Image barrier */
    int            gpu_faulted;

    /* Fallback fixed UBO bank (used only if upload ring ever fills). */
    DkMemBlock     ubo_mem;
    DkGpuAddr      ubo_vs_gpu;
    DkGpuAddr      ubo_vsc_gpu;
    DkGpuAddr      ubo_fs_gpu;
    DkGpuAddr      ubo_fix_gpu;

    /* Live NV2A method shadow pointer from executor (for SET_CLEAR_RECT / zmax). */
    const uint32_t *last_regs;

    /* Auxiliary surfaces (single-pass zconv with ARGB/ABGR HW view swizzle,
     * fill_steady 1x1 ping-pong, dynamic cubes). */
    DkImage        zconv_img;
    DkImageView    zconv_view;
    DkImageView    zconv_view_abgr;
    uint32_t       zconv_desc_argb;
    uint32_t       zconv_desc_abgr;
    uint32_t       zconv_w, zconv_h;
    uint32_t       zconv_off, zconv_bytes;
    uint32_t       zconv_va, zconv_seq;

    DkImage        steady_img[2];
    DkImageView    steady_view[2];
    uint32_t       steady_desc[2];
    int            steady_cur;
    int            steady_on;
    int            steady_inited;

    DkCube         cubes[DK_MAX_CUBES];

    /* Settings */
    float          scale;
    float          small_scale;
    int            square;
    int            fxaa_on;
    float          sharpen;
    int            fill_on;
    int            edge_trim;
    int            rt_edge_on;
    int            cube_on;
    int            mips_on;
    float          aniso;
    float          lod_bias;
    int            color_z_on;
    int            ztex_on;
    int            sgn_on;
    int            movie_hd;
    float          movie_scale;
    int            flip_y;
    int            tiled_cache_on;
    int            z_compress_on;

    /* O(1) shader caches */
    const DkShader *vs_fixed_sh;
    int             last_fs_valid;
    int             last_fs_mode;
    Nv2aPshKey      last_fs_pk;
    const DkShader *last_fs_sh;
    struct {
        uint32_t        gen;
        const DkShader *sh;
    } vp_cache[DK_VP_CACHE_SZ];
    struct {
        uint8_t         valid;
        uint8_t         mode;
        Nv2aPshKey      pk;
        const DkShader *sh;
    } fs_cache[DK_FS_CACHE_SZ];

    /* Per-frame O(1) VP constant (16-slot) & attr_const upload caches. */
    struct {
        uint32_t  tag;
        uint32_t  gen;
        DkGpuAddr gpu;
    } vsc_cache[DK_VSC_CACHE_SZ];
    uint32_t         aconst_last_gen;
    DkGpuAddr        aconst_last_gpu;
    DkVtxAttribState const_attribs[NV2A_RAW_ATTRS];
    DkResHandle      white_handle;
    DkResHandle      black_cube_handle;

    /* Full GPU state shadow cache to eliminate redundant Deko3D state commands. */
    struct {
        int                 valid;
        int                 regs_valid;
        uint32_t            state_regs[22];
        uint32_t            sgn_eq;
        const DkSurf       *cs;
        const DkSurf       *zs;
        const DkImageView  *cv;
        const DkImageView  *zv;
        DkViewport          vp;
        DkScissor           sc;
        DkRasterizerState   rast;
        DkDepthStencilState ds;
        DkColorState        col;
        DkColorWriteState   cw;
        DkBlendState        bl;
        float               bconst[4];
        uint8_t             sref, smask, swmask;
        const DkShader     *vs;
        const DkShader     *fs;
        DkResHandle         tex_h[4];
        DkGpuAddr           ubo_vs_gpu;
        DkGpuAddr           ubo_vsc_gpu;
        DkGpuAddr           ubo_fs_gpu;
        int                 last_vsu_valid;
        DkVsUniforms        last_vsu;
        DkGpuAddr           last_vsu_gpu;
        int                 last_fsu_valid;
        DkFsUniforms        last_fsu;
        DkGpuAddr           last_fsu_gpu;
        uint32_t            num_bufs;
        DkVtxAttribState    attribs[NV2A_RAW_ATTRS];
        DkVtxBufferState    bufs[NV2A_RAW_ATTRS];
        DkBufExtents        buf_ext[NV2A_RAW_ATTRS];
    } st;

    /* Fill control */
    volatile int   fill_hold;
    volatile int   fill_freeze;

    /* Last shown surface for present */
    DkSurf        *last_surf;

    /* O(1) direct-mapped per-frame vertex upload dedup cache (reset in O(1) via tag). */
    struct {
        uint32_t       tag;
        uint32_t       epoch;
        const uint8_t *ptr;
        uint32_t       stride;
        uint32_t       bytes;
        DkGpuAddr      gpu;
    } vcache[DK_VCACHE_SZ];
    uint32_t       vcache_tag;

    /* Persistent 2x16 MiB ping-pong GPU-side static VBO cache: switching banks
     * on fill retires the full bank cleanly without stalling all 3 in-flight
     * GPU frames (eliminating mid-drive city-streaming hitches). */
    DkMemBlock     svbo_mem;
    uint8_t       *svbo_cpu;
    DkGpuAddr      svbo_gpu;
    uint32_t       svbo_bank;
    uint32_t       svbo_off;
    uint32_t       svbo_used;
    uint32_t       svbo_bank_retire_frame[DK_SVBO_BANKS];
    uint32_t       svbo_bank_retire_slot[DK_SVBO_BANKS];
    int            svbo_dirty;
    int            svbo_need_reset;
    int            svbo_audit;
    uint32_t       stat_svbo_flips;
    uint32_t       stat_svbo_stale;
    uint32_t       stat_vcache_stale;
    struct {
        const uint8_t *ptr;
        uint32_t       bytes;
        uint32_t       stride;
        uint32_t       last_frame;
        uint32_t       last_epoch;
        uint8_t        is_dynamic;
        uint8_t        stable_frames;
        uint8_t        _pad[2];
        uint64_t       full_hash;
        uint64_t       samp_hash;
        DkGpuAddr      gpu;
    } svbo[DK_SVBO_SLOTS];
    struct {
        const uint8_t *ptr;
        uint32_t       bytes;
        uint32_t       stride;
        uint32_t       last_frame;
    } svbo_dyn[DK_SVBO_DYN_SLOTS];

    /* Per-frame presentation interval pacing stats (active under MC3_PERF). */
    uint64_t       pace_prev_tick;
    float          pace_ms[256];
    uint32_t       pace_n;
    uint32_t       pace_jitter;

    /* Stats & per-phase CPU profiler (in ARM system ticks, active only under MC3_PERF). */
    int               perf_on;
    volatile uint32_t stat_frames;
    uint32_t          stat_draws;
    uint32_t          stat_clears;
    uint32_t          stat_blits;
    uint32_t          stat_sgn_draws;
    uint32_t          stat_cz_loads;
    uint32_t          stat_zconv;
    uint32_t          stat_up_peak;
    uint32_t          stat_up_drops;
    uint32_t          stat_cmd_peak;
    uint32_t          stat_vsc_hits;
    uint32_t          stat_vsc_miss;
    uint32_t          stat_svbo_hits;
    uint32_t          stat_ez_draws;
    uint32_t          stat_at_draws;
    uint32_t          stat_rt_barriers;
    uint32_t          stat_submits;
    uint64_t          prof_surf;
    uint64_t          prof_tex;
    uint64_t          prof_sh;
    uint64_t          prof_vtx;
    uint64_t          prof_ubo;
    uint64_t          prof_st;
    uint64_t          prof_draw;
    uint64_t          prof_clr;
    uint64_t          prof_flip;
} g_dk;

/* Movie YUV frame staging (written by Bink decode thread, read by render thread). */
static pthread_mutex_t g_mv_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int         active;
    uint32_t    va, w, h;
    uint8_t    *y, *u, *v;
    int         ys, us, vs;
    float       m[12];
    float       alpha;
    uint32_t    tex_fmt;
    int         shown;
    int         dirty;
    DkImage     img_y, img_u, img_v, out_img;
    DkImageView view_y, view_u, view_v, out_view;
    uint32_t    desc_y, desc_u, desc_v, out_desc;
    uint32_t    off_y, sz_y, off_u, sz_u, off_v, sz_v, off_out, sz_out;
    uint32_t    alloc_w, alloc_h;
} g_mv;

static inline uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static inline uint32_t to_stored(uint32_t v, uint32_t stored, uint32_t logical)
{
    if (!logical) return v;
    return (uint32_t)(((uint64_t)v * stored + (logical >> 1)) / logical);
}

/* Exact ceiling pixel boundary matching nv2a_snap()'s (v * s + 0.5) edge rule:
 * pixel i (center i + 0.5) is covered iff ceil(v0 * s) <= i < ceil(v1 * s). */
static inline uint32_t to_stored_ceil(uint32_t v, uint32_t stored, uint32_t logical)
{
    if (!logical) return v;
    return (uint32_t)(((uint64_t)v * stored + (logical - 1u)) / logical);
}

static inline uint64_t dk_prof_tick(void)
{
    return g_dk.perf_on ? armGetSystemTick() : 0u;
}

static inline void invalidate_gpu_state(void)
{
    g_dk.st.valid = 0;
    g_dk.st.regs_valid = 0;
    g_dk.st.ubo_vs_gpu = 0;
    g_dk.st.ubo_vsc_gpu = 0;
    g_dk.st.ubo_fs_gpu = 0;
}

static void dk_debug_cb(void *user, const char *ctx, DkResult res, const char *msg)
{
    (void)user;
    fprintf(stderr, "  [DK-DBG] %s (%d): %s\n", ctx ? ctx : "?", (int)res, msg ? msg : "");
}

static void push_ubo(DkCmdBuf cb, DkGpuAddr addr, uint32_t total_sz, const void *data)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t off = 0;
    while (off < total_sz) {
        uint32_t n = total_sz - off;
        if (n > DK_PUSH_CHUNK)
            n = DK_PUSH_CHUNK;
        dkCmdBufPushConstants(cb, addr, total_sz, off, n, p + off);
        off += n;
    }
}

/* Stream UBOs through the triple-buffered 256-byte-aligned upload ring so the
 * GPU never stalls on inline push_ubo WFI between draws. */
static DkGpuAddr upload_ubo(const void *data, uint32_t total_sz, DkGpuAddr fallback_gpu)
{
    DkGpuAddr gpu = 0;
    void *dst = dk_upload_alloc(&g_dk.upload, total_sz, DK_UNIFORM_BUF_ALIGNMENT, &gpu);
    if (dst) {
        memcpy(dst, data, total_sz);
        return gpu;
    }
    push_ubo(g_dk.cb, fallback_gpu, total_sz, data);
    return fallback_gpu;
}

static void emit_barrier(DkBarrier mode, uint32_t inv)
{
    if (g_dk.tiled_cache_on && mode == DkBarrier_Full && g_dk.pending_render)
        dkCmdBufTiledCacheOp(g_dk.cb, DkTiledCacheOp_Flush);
    dkCmdBufBarrier(g_dk.cb, mode, inv);
    if (mode != DkBarrier_None) {
        g_dk.pending_render = 0;
        if (inv & DkInvalidateFlags_Image) {
            g_dk.img_sync_seq = g_dk.surf.seq;
            g_dk.stat_rt_barriers++;
        }
        if (mode == DkBarrier_Full)
            g_dk.pending_transfer = 0;
    }
}

/* Fast 4-way unrolled 64-bit full-buffer hash (~8 GB/s in cached guest RAM).
 * Used for all buffers <= 4 KiB and for all 4 probation frames of larger VBs
 * so no dynamic buffer can ever slip into SVBO via a sparse-sample collision. */
static inline uint64_t svbo_hash_full(const uint8_t *ptr, uint32_t bytes)
{
    uint64_t h0 = 14695981039346656037ull ^ bytes;
    uint64_t h1 = 0x9E3779B97F4A7C15ull ^ ((uint64_t)bytes << 32);
    uint64_t h2 = 0xBF58476D1CE4E5B9ull;
    uint64_t h3 = 0x94D049BB133111EBull;
    uint32_t i = 0;

    for (; i + 32u <= bytes; i += 32u) {
        uint64_t a, b, c, d;
        memcpy(&a, ptr + i,      8);
        memcpy(&b, ptr + i + 8,  8);
        memcpy(&c, ptr + i + 16, 8);
        memcpy(&d, ptr + i + 24, 8);
        h0 = (h0 ^ a) * 1099511628211ull;
        h1 = (h1 ^ b) * 1099511628211ull;
        h2 = (h2 ^ c) * 1099511628211ull;
        h3 = (h3 ^ d) * 1099511628211ull;
    }
    for (; i + 8u <= bytes; i += 8u) {
        uint64_t w;
        memcpy(&w, ptr + i, 8);
        h0 = (h0 ^ w) * 1099511628211ull;
    }
    for (; i < bytes; i++)
        h0 = (h0 ^ ptr[i]) * 1099511628211ull;

    h0 ^= (h1 * 0x9E3779B97F4A7C15ull) ^ (h2 * 0xBF58476D1CE4E5B9ull) ^ (h3 * 0x94D049BB133111EBull);
    h0 ^= h0 >> 33;
    return h0;
}

/* 64-point odd-stride 64-bit hash for proven-static large VBs (> 4 KiB). */
static inline uint64_t svbo_hash_samp(const uint8_t *ptr, uint32_t bytes)
{
    uint64_t h = 14695981039346656037ull ^ bytes;
    uint32_t step = ((bytes / 64u) & ~7u) | 8u;
    uint32_t i;
    for (i = 0; i + 8u <= bytes; i += step) {
        uint64_t w;
        memcpy(&w, ptr + i, 8);
        h = (h ^ w) * 1099511628211ull;
    }
    {
        uint64_t tail;
        memcpy(&tail, ptr + bytes - 8u, 8);
        h = (h ^ tail) * 1099511628211ull;
    }
    return h;
}

static inline uint32_t svbo_key_hash(const uint8_t *ptr, uint32_t bytes, uint32_t stride)
{
    return (uint32_t)(((uintptr_t)ptr >> 4) ^ ((uintptr_t)ptr >> 15) ^
                      (bytes * 2654435761u) ^ (stride * 40503u));
}

static int svbo_dyn_contains(const uint8_t *ptr, uint32_t bytes, uint32_t stride)
{
    uint32_t h0 = svbo_key_hash(ptr, bytes, stride);
    uint32_t probe;
    for (probe = 0; probe < 4u; probe++) {
        uint32_t idx = (h0 + probe) & (DK_SVBO_DYN_SLOTS - 1u);
        if (g_dk.svbo_dyn[idx].ptr == ptr &&
            g_dk.svbo_dyn[idx].bytes == bytes &&
            g_dk.svbo_dyn[idx].stride == stride) {
            g_dk.svbo_dyn[idx].last_frame = g_dk.frame_id;
            return 1;
        }
    }
    return 0;
}

static void svbo_dyn_mark(const uint8_t *ptr, uint32_t bytes, uint32_t stride)
{
    uint32_t h0 = svbo_key_hash(ptr, bytes, stride);
    uint32_t probe, victim = h0 & (DK_SVBO_DYN_SLOTS - 1u);
    uint32_t oldest_frame = UINT32_MAX;
    for (probe = 0; probe < 4u; probe++) {
        uint32_t idx = (h0 + probe) & (DK_SVBO_DYN_SLOTS - 1u);
        if (!g_dk.svbo_dyn[idx].ptr ||
            (g_dk.svbo_dyn[idx].ptr == ptr &&
             g_dk.svbo_dyn[idx].bytes == bytes &&
             g_dk.svbo_dyn[idx].stride == stride)) {
            victim = idx;
            break;
        }
        if (g_dk.svbo_dyn[idx].last_frame < oldest_frame) {
            oldest_frame = g_dk.svbo_dyn[idx].last_frame;
            victim = idx;
        }
    }
    g_dk.svbo_dyn[victim].ptr = ptr;
    g_dk.svbo_dyn[victim].bytes = bytes;
    g_dk.svbo_dyn[victim].stride = stride;
    g_dk.svbo_dyn[victim].last_frame = g_dk.frame_id;
}

static int svbo_lookup_or_upload(const uint8_t *ptr, uint32_t bytes, uint32_t stride,
                                 uint32_t vtx_epoch, uint32_t xform, uint32_t tex0,
                                 DkGpuAddr *out_gpu)
{
    uint32_t h0, probe;
    int empty = -1;

    if (!g_dk.svbo_cpu || bytes < 512u || bytes > 524288u || vtx_epoch == 0u)
        return 0;

    h0 = svbo_key_hash(ptr, bytes, stride);
    for (probe = 0; probe < 4u; probe++) {
        uint32_t idx = (h0 + probe) & (DK_SVBO_SLOTS - 1u);
        if (g_dk.svbo[idx].ptr == ptr &&
            g_dk.svbo[idx].bytes == bytes &&
            g_dk.svbo[idx].stride == stride) {
            if (g_dk.svbo[idx].is_dynamic)
                return 0;
            /* Same frame + identical vtx_epoch (no semaphore/notify/inline
             * between draws) on a proven-static VB: guaranteed unchanged. */
            if (g_dk.svbo[idx].last_frame == g_dk.frame_id &&
                g_dk.svbo[idx].last_epoch == vtx_epoch &&
                g_dk.svbo[idx].stable_frames >= 4u) {
                if (__builtin_expect(g_dk.svbo_audit, 0)) {
                    const uint8_t *cached = g_dk.svbo_cpu + (g_dk.svbo[idx].gpu - g_dk.svbo_gpu);
                    if (memcmp(cached, ptr, bytes) != 0) {
                        g_dk.stat_svbo_stale++;
                        if (g_dk.stat_svbo_stale <= 40u)
                            fprintf(stderr, "  [SVBO-STALE-FAST] f=%u bytes=%u st=%u ep=%u xf=%u tex0=0x%08X\n",
                                    g_dk.frame_id, bytes, stride, vtx_epoch, xform, tex0);
                    }
                }
                *out_gpu = g_dk.svbo[idx].gpu;
                g_dk.stat_svbo_hits++;
                return 1;
            }
            {
                int match;
                if (bytes <= 4096u || g_dk.svbo[idx].stable_frames < 4u) {
                    uint64_t fh = svbo_hash_full(ptr, bytes);
                    match = (fh == g_dk.svbo[idx].full_hash);
                } else {
                    uint64_t sh = svbo_hash_samp(ptr, bytes);
                    match = (sh == g_dk.svbo[idx].samp_hash);
                }
                if (match) {
                    if (__builtin_expect(g_dk.svbo_audit, 0)) {
                        const uint8_t *cached = g_dk.svbo_cpu + (g_dk.svbo[idx].gpu - g_dk.svbo_gpu);
                        if (memcmp(cached, ptr, bytes) != 0) {
                            g_dk.stat_svbo_stale++;
                            if (g_dk.stat_svbo_stale <= 40u)
                                fprintf(stderr, "  [SVBO-STALE-HASH] f=%u bytes=%u st=%u stable=%u ep=%u xf=%u tex0=0x%08X\n",
                                        g_dk.frame_id, bytes, stride, g_dk.svbo[idx].stable_frames,
                                        vtx_epoch, xform, tex0);
                        }
                    }
                    if (g_dk.svbo[idx].last_frame != g_dk.frame_id && g_dk.svbo[idx].stable_frames < 255u)
                        g_dk.svbo[idx].stable_frames++;
                    g_dk.svbo[idx].last_frame = g_dk.frame_id;
                    g_dk.svbo[idx].last_epoch = vtx_epoch;
                    *out_gpu = g_dk.svbo[idx].gpu;
                    g_dk.stat_svbo_hits++;
                    return 1;
                }
            }
            /* Guest CPU modified this buffer: mark dynamic permanently across
             * bank flips and stream via the triple-buffered upload ring. */
            g_dk.svbo[idx].is_dynamic = 1;
            svbo_dyn_mark(ptr, bytes, stride);
            return 0;
        }
        if (!g_dk.svbo[idx].ptr && empty < 0)
            empty = (int)idx;
    }
    /* Skip re-admitting VBs previously observed to mutate across bank flips. */
    if (svbo_dyn_contains(ptr, bytes, stride))
        return 0;
    if (empty < 0) {
        if (g_dk.svbo_used >= (DK_SVBO_SLOTS * 3u) / 4u)
            g_dk.svbo_need_reset = 1;
        return 0;
    }
    {
        /* 128-byte Maxwell GPU L2 cache-line alignment so new uploads never
         * share an L2 cache line with an adjacent in-flight static VBO. */
        uint32_t off = align_up(g_dk.svbo_off, 128u);
        uint32_t bank_base = g_dk.svbo_bank * DK_SVBO_BANK_SZ;
        uint64_t fh, sh;
        if (off > DK_SVBO_BANK_SZ || bytes > DK_SVBO_BANK_SZ - off) {
            g_dk.svbo_need_reset = 1;
            return 0;
        }
        fh = svbo_hash_full(ptr, bytes);
        sh = (bytes > 4096u) ? svbo_hash_samp(ptr, bytes) : fh;
        memcpy(g_dk.svbo_cpu + bank_base + off, ptr, bytes);
        g_dk.svbo_off = off + bytes;
        g_dk.svbo_used++;
        g_dk.svbo[empty].ptr = ptr;
        g_dk.svbo[empty].bytes = bytes;
        g_dk.svbo[empty].stride = stride;
        g_dk.svbo[empty].last_frame = g_dk.frame_id;
        g_dk.svbo[empty].last_epoch = vtx_epoch;
        g_dk.svbo[empty].is_dynamic = 0;
        g_dk.svbo[empty].stable_frames = 0;
        g_dk.svbo[empty].full_hash = fh;
        g_dk.svbo[empty].samp_hash = sh;
        g_dk.svbo[empty].gpu = g_dk.svbo_gpu + bank_base + off;
        g_dk.svbo_dirty = 1;
        *out_gpu = g_dk.svbo[empty].gpu;
        return 1;
    }
}

static void sync_gpu_caches(int need_full, int need_rt_barrier)
{
    uint32_t inv = 0;
    DkBarrier mode = DkBarrier_None;
    if (dk_tex_take_transfers_dirty(g_dk.tex))
        g_dk.pending_transfer = 1;
    if (dk_tex_take_descs_dirty(g_dk.tex))
        inv |= DkInvalidateFlags_Descriptors;
    if (dk_shader_take_code_dirty(g_dk.sh))
        inv |= DkInvalidateFlags_Shader;
    if (g_dk.svbo_dirty) {
        inv |= DkInvalidateFlags_L2Cache;
        g_dk.svbo_dirty = 0;
    }
    if (need_full || g_dk.pending_transfer) {
        mode = DkBarrier_Full;
        inv |= DkInvalidateFlags_Image;
    } else if (need_rt_barrier) {
        mode = DkBarrier_Fragments;
        inv |= DkInvalidateFlags_Image;
    }
    if (mode != DkBarrier_None || inv != 0)
        emit_barrier(mode, inv);
}

static void dk_cmd_add_mem(void *user, DkCmdBuf cb, size_t min_req)
{
    uint32_t s = g_dk.slot;
    uint32_t slice = DK_CMD_MEM_SZ / DK_FRAMES;
    uint32_t want = align_up((uint32_t)(min_req + DK_CMD_SLACK > DK_CMD_PIECE
                                        ? min_req + DK_CMD_SLACK : DK_CMD_PIECE),
                             DK_MEMBLOCK_ALIGNMENT);
    (void)user;
    if (g_dk.cmd_used[s] + want <= slice) {
        dkCmdBufAddMemory(cb, g_dk.cmd_mem, s * slice + g_dk.cmd_used[s], want - DK_CMD_SLACK);
        g_dk.cmd_used[s] += want;
        return;
    }
    {
        uint32_t idx = g_dk.cmd_overflow_used[s];
        if (idx < DK_MAX_CMD_OVERFLOW) {
            if (!g_dk.cmd_overflow[s][idx] || g_dk.cmd_overflow_sz[s][idx] < want) {
                uint32_t bsz = want > (1u << 20) ? want : (1u << 20);
                DkMemBlockMaker mm;
                if (g_dk.cmd_overflow[s][idx])
                    dkMemBlockDestroy(g_dk.cmd_overflow[s][idx]);
                fprintf(stderr, "  [DK] alloc cmdbuf overflow slot=%u idx=%u (%u KiB)\n",
                        s, idx, bsz >> 10);
                fflush(stderr);
                dkMemBlockMakerDefaults(&mm, g_dk.dev, bsz);
                mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
                g_dk.cmd_overflow[s][idx] = dkMemBlockCreate(&mm);
                g_dk.cmd_overflow_sz[s][idx] = bsz;
            }
            if (g_dk.cmd_overflow[s][idx]) {
                dkCmdBufAddMemory(cb, g_dk.cmd_overflow[s][idx], 0,
                                  g_dk.cmd_overflow_sz[s][idx] - DK_CMD_SLACK);
                g_dk.cmd_overflow_used[s] = idx + 1u;
            }
        }
    }
}

static int dk_check_queue(const char *where)
{
    if (g_dk.gpu_faulted)
        return 0;
    if (dkQueueIsInErrorState(g_dk.queue)) {
        fprintf(stderr, "  [DK] GPU queue entered error state before %s\n", where);
        fflush(stderr);
        g_dk.gpu_faulted = 1;
        return 0;
    }
    return 1;
}

static void cmdbuf_begin_frame(void)
{
    uint32_t slot_sz = DK_CMD_MEM_SZ / DK_FRAMES;
    uint32_t first_sz = DK_CMD_PIECE < slot_sz ? DK_CMD_PIECE : slot_sz;
    if (g_dk.cmd_open)
        return;
    dkFenceWait(&g_dk.frame_fences[g_dk.slot], -1);
    if (g_dk.svbo_need_reset) {
        uint32_t cur_bank = g_dk.svbo_bank;
        uint32_t next_bank = cur_bank ^ 1u;
        g_dk.svbo_bank_retire_frame[cur_bank] = g_dk.frame_id;
        g_dk.svbo_bank_retire_slot[cur_bank] = (g_dk.slot + DK_FRAMES - 1u) % DK_FRAMES;
        /* Only wait on next_bank's retiring fence if it was retired fewer than
         * DK_FRAMES ago (virtually never with 16 MiB banks -> zero GPU stall!). */
        if (g_dk.svbo_bank_retire_frame[next_bank] != 0u &&
            (g_dk.frame_id - g_dk.svbo_bank_retire_frame[next_bank]) < DK_FRAMES) {
            dkFenceWait(&g_dk.frame_fences[g_dk.svbo_bank_retire_slot[next_bank]], -1);
        }
        g_dk.svbo_bank = next_bank;
        g_dk.svbo_off = 0;
        g_dk.svbo_used = 0;
        memset(g_dk.svbo, 0, sizeof(g_dk.svbo));
        g_dk.svbo_need_reset = 0;
        g_dk.stat_svbo_flips++;
    }
    dk_img_pool_drain_slot(&g_dk.img_pool, g_dk.slot);
    dkCmdBufClear(g_dk.cb);
    dkCmdBufAddMemory(g_dk.cb, g_dk.cmd_mem, g_dk.slot * slot_sz, first_sz - DK_CMD_SLACK);
    g_dk.cmd_used[g_dk.slot] = first_sz;
    g_dk.cmd_overflow_used[g_dk.slot] = 0;
    dk_upload_begin_slot(&g_dk.upload, g_dk.slot);

    /* O(1) per-frame reset of vertex/vsc upload caches & UBO/state shadows. */
    if (++g_dk.vcache_tag == 0) {
        memset(g_dk.vcache, 0, sizeof(g_dk.vcache));
        memset(g_dk.vsc_cache, 0, sizeof(g_dk.vsc_cache));
        g_dk.vcache_tag = 1;
    }
    g_dk.aconst_last_gen = 0;
    g_dk.aconst_last_gpu = 0;
    invalidate_gpu_state();
    g_dk.st.last_vsu_valid = 0;
    g_dk.st.last_fsu_valid = 0;

    dk_tex_bind_sets(g_dk.tex, g_dk.cb);
    if (g_dk.tiled_cache_on)
        dkCmdBufTiledCacheOp(g_dk.cb, DkTiledCacheOp_Enable);
    /* Invalidate GPU L2 & shader/constant caches for the recycled upload ring slot. */
    dkCmdBufBarrier(g_dk.cb, DkBarrier_None, DkInvalidateFlags_L2Cache | DkInvalidateFlags_Shader);
    dk_tex_ensure_uploaded(g_dk.tex, g_dk.cb, &g_dk.upload);

    /* Initialize fill_steady 1x1 ping-pong surfaces to 1.0 ("start filled") once. */
    if (g_dk.steady_on && !g_dk.steady_inited) {
        int i;
        DkScissor sc = { 0, 0, 1, 1 };
        dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
        for (i = 0; i < 2; i++) {
            const DkImageView *stv = &g_dk.steady_view[i];
            dkCmdBufBindRenderTargets(g_dk.cb, &stv, 1, NULL);
            dkCmdBufClearColorFloat(g_dk.cb, 0, DkColorMask_RGBA, 1.0f, 1.0f, 1.0f, 1.0f);
        }
        dkCmdBufBarrier(g_dk.cb, DkBarrier_Full, DkInvalidateFlags_Image);
        g_dk.steady_inited = 1;
    }

    g_dk.pending_render = 0;
    g_dk.pending_transfer = 0;
    g_dk.sub_draws = 0;
    g_dk.cmd_open = 1;
}

/* Mid-frame submission: finishes the current command list and kicks the GPU
 * immediately while keeping g_dk.cb open on the remaining command/upload slice
 * of the same frame slot (all bound GPU state remains intact across lists). */
static void cmdbuf_flush_midframe(void)
{
    DkCmdList list;
    if (!g_dk.cmd_open || g_dk.sub_draws == 0)
        return;
    list = dkCmdBufFinishList(g_dk.cb);
    if (dk_check_queue("midframe submit")) {
        dkQueueSubmitCommands(g_dk.queue, list);
        dkQueueFlush(g_dk.queue);
    }
    /* Advance upload ring past Maxwell's 128B L2 cache line & invalidate L2
     * at the start of the continued list so concurrent GPU reads from List 1
     * cannot leave stale pre-write L2 lines overlapping List 2 writes. */
    g_dk.upload.off = align_up(g_dk.upload.off, 256u);
    dkCmdBufBarrier(g_dk.cb, DkBarrier_None, DkInvalidateFlags_L2Cache);
    g_dk.sub_draws = 0;
    g_dk.stat_submits++;
}

static void cmdbuf_submit_flush(int signal_fence)
{
    DkCmdList list;
    if (!g_dk.cmd_open)
        return;
    list = dkCmdBufFinishList(g_dk.cb);
    if (dk_check_queue("submit")) {
        dkQueueSubmitCommands(g_dk.queue, list);
        if (signal_fence)
            dkQueueSignalFence(g_dk.queue, &g_dk.frame_fences[g_dk.slot], false);
        dkQueueFlush(g_dk.queue);
    }
    g_dk.sub_draws = 0;
    g_dk.stat_submits++;
    g_dk.cmd_open = 0;
}

static void clear_fresh_color(DkSurf *cs)
{
    const DkImageView *cv = &cs->color_view;
    DkScissor sc = { 0, 0, cs->pw, cs->ph };
    dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, NULL);
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
    dkCmdBufClearColorFloat(g_dk.cb, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
    cs->drawn_seq = ++g_dk.surf.seq;
    g_dk.pending_render = 1;
    invalidate_gpu_state();
}

static void clear_fresh_depth(DkSurf *zs)
{
    DkScissor sc = { 0, 0, zs->pw, zs->ph };
    dkCmdBufBindRenderTargets(g_dk.cb, NULL, 0, &zs->depth_view);
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
    dkCmdBufClearDepthStencil(g_dk.cb, true, 1.0f, 0xFF, 0);
    zs->drawn_seq = ++g_dk.surf.seq;
    g_dk.pending_render = 1;
    invalidate_gpu_state();
}

static int dk_query_docked(void)
{
    int real_docked = (appletGetOperationMode() == AppletOperationMode_Console) ? 1 : 0;
    return saltynx_is_docked(real_docked) ? 1 : 0;
}

static int dk_create_swapchain(uint32_t w, uint32_t h)
{
    DkImageLayoutMaker lm;
    DkImageLayout fb_layout;
    DkSwapchainMaker scm;
    const DkImage *fb_ptrs[DK_FRAMES];
    uint32_t fb_sz, fb_align, i;
    NWindow *nwin = nwindowGetDefault();

    if (nwin) {
        nwindowSetDimensions(nwin, w, h);
        nwindowSetTransform(nwin, 0);
    }
    dkImageLayoutMakerDefaults(&lm, g_dk.dev);
    lm.type = DkImageType_2D;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    lm.mipLevels = 1;
    dkImageLayoutInitialize(&fb_layout, &lm);
    fb_sz = (uint32_t)dkImageLayoutGetSize(&fb_layout);
    fb_align = dkImageLayoutGetAlignment(&fb_layout);
    for (i = 0; i < DK_FRAMES; i++) {
        uint32_t off = dk_img_pool_alloc(&g_dk.img_pool, fb_sz, fb_align);
        if (off == UINT32_MAX) {
            fprintf(stderr, "  [DK] out of image pool for swapchain fb %u (%ux%u)\n", i, w, h);
            return 0;
        }
        g_dk.fb_off[i] = off;
        g_dk.fb_bytes[i] = fb_sz;
        dkImageInitialize(&g_dk.fb_imgs[i], &fb_layout, g_dk.img_pool.mem, off);
        dkImageViewDefaults(&g_dk.fb_views[i], &g_dk.fb_imgs[i]);
        fb_ptrs[i] = &g_dk.fb_imgs[i];
    }
    dkSwapchainMakerDefaults(&scm, g_dk.dev, nwin, fb_ptrs, DK_FRAMES);
    g_dk.swapchain = dkSwapchainCreate(&scm);
    if (!g_dk.swapchain) {
        fprintf(stderr, "  [DK] dkSwapchainCreate failed (%ux%u)\n", w, h);
        return 0;
    }
    dkSwapchainSetSwapInterval(g_dk.swapchain, g_dk.swap_interval);
    g_dk.fb_w = w;
    g_dk.fb_h = h;
    return 1;
}

static void dk_reconfigure_display(int docked)
{
    uint32_t nw = docked ? DK_FB_DOCKED_W : DK_FB_HANDHELD_W;
    uint32_t nh = docked ? DK_FB_DOCKED_H : DK_FB_HANDHELD_H;
    uint32_t i;

    if (g_dk.cmd_open)
        cmdbuf_submit_flush(0);
    if (dk_check_queue("reconfigure"))
        dkQueueWaitIdle(g_dk.queue);

    if (g_dk.swapchain) {
        dkSwapchainDestroy(g_dk.swapchain);
        g_dk.swapchain = NULL;
    }
    for (i = 0; i < DK_FRAMES; i++) {
        if (g_dk.fb_bytes[i] > 0) {
            dk_img_pool_free(&g_dk.img_pool, g_dk.fb_off[i], g_dk.fb_bytes[i]);
            g_dk.fb_bytes[i] = 0;
        }
    }
    for (i = 0; i < DK_IMG_DEFER_SLOTS; i++)
        dk_img_pool_drain_slot(&g_dk.img_pool, i);

    if (g_dk.scale_auto) {
        float ns = docked ? DK_SCALE_DOCKED : DK_SCALE_HANDHELD;
        if (ns != g_dk.scale) {
            g_dk.scale = ns;
            dk_surf_cache_rescale(&g_dk.surf, ns);
            g_dk.last_surf = NULL;
            if (g_dk.zconv_bytes > 0) {
                dk_img_pool_free(&g_dk.img_pool, g_dk.zconv_off, g_dk.zconv_bytes);
                g_dk.zconv_bytes = 0;
                g_dk.zconv_w = 0;
                g_dk.zconv_h = 0;
                g_dk.zconv_va = 0;
                g_dk.zconv_seq = 0;
            }
        }
    }

    if (!dk_create_swapchain(nw, nh)) {
        fprintf(stderr, "  [DK] display reconfigure to %ux%u failed; falling back to 1280x720\n", nw, nh);
        (void)dk_create_swapchain(DK_FB_HANDHELD_W, DK_FB_HANDHELD_H);
    }
    g_dk.docked = docked;
    fprintf(stderr, "  [DK] display mode -> %s (%ux%u, scale=%g)\n",
            docked ? "docked" : "handheld", g_dk.fb_w, g_dk.fb_h, g_dk.scale);
}

static int dk_init(void)
{
    DkDeviceMaker dm;
    DkQueueMaker qm;
    DkCmdBufMaker cbm;
    DkMemBlockMaker mm;
    uint32_t i;
    const char *e;
    char pack_path[512];
    char miss_path[512];

    if (g_dk.inited)
        return 1;
    if (g_dk.failed)
        return 0;

    g_dk.frame_id = 1;
    g_dk.vcache_tag = 1;
    g_dk.docked = dk_query_docked();
    g_dk.fb_w = g_dk.docked ? DK_FB_DOCKED_W : DK_FB_HANDHELD_W;
    g_dk.fb_h = g_dk.docked ? DK_FB_DOCKED_H : DK_FB_HANDHELD_H;

    /* Read runtime settings (default: 720p handheld / 1080p docked). */
    e = getenv("RECOMP_GL_SCALE");
    if (e && e[0] && strcmp(e, "auto") != 0) {
        g_dk.scale_auto = 0;
        g_dk.scale = (float)atof(e);
    } else {
        g_dk.scale_auto = 1;
        g_dk.scale = g_dk.docked ? DK_SCALE_DOCKED : DK_SCALE_HANDHELD;
    }
    if (g_dk.scale < 0.5f) g_dk.scale = 0.5f;
    if (g_dk.scale > 5.0f) g_dk.scale = 5.0f;
    e = getenv("RECOMP_GL_SMALL_SCALE"); g_dk.small_scale = (e && atof(e) > 0.0) ? (float)atof(e) : 0.0f;
    e = getenv("RECOMP_GL_SQUARE");      g_dk.square = !(e && e[0] == '0') && xbox_video_widescreen();
    e = getenv("RECOMP_GL_FXAA");        g_dk.fxaa_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_SHARPEN");     g_dk.sharpen = e ? (float)atof(e) : 0.5f;
    if (g_dk.sharpen < 0.0f) g_dk.sharpen = 0.0f;
    if (g_dk.sharpen > 1.0f) g_dk.sharpen = 1.0f;
    e = getenv("RECOMP_GL_FILL");        g_dk.fill_on = !(e && e[0] == '0') && xbox_video_widescreen();
    e = getenv("RECOMP_GL_FILL_STEADY"); g_dk.steady_on = (e && e[0] == '1');
    e = getenv("RECOMP_GL_EDGE_TRIM");   g_dk.edge_trim = (e && atoi(e) > 0) ? atoi(e) : 0;
    if (g_dk.edge_trim > 16) g_dk.edge_trim = 16;
    e = getenv("RECOMP_GL_RT_EDGE");     g_dk.rt_edge_on = (e && e[0] == '1');
    e = getenv("RECOMP_DK_CUBE");        g_dk.cube_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_MIPS");        g_dk.mips_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_ANISO");       g_dk.aniso = e ? (float)atof(e) : 4.0f;
    e = getenv("RECOMP_GL_LOD_BIAS");    g_dk.lod_bias = e ? (float)atof(e) : -0.25f;
    e = getenv("RECOMP_GL_COLOR_Z");     g_dk.color_z_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_DEPTH_TEX");   g_dk.ztex_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_SIGNED_BLEND");g_dk.sgn_on = !(e && e[0] == '0');
    e = getenv("MC3_MOVIE_HD");          g_dk.movie_hd = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_MOVIE_SCALE"); g_dk.movie_scale = e ? (float)atof(e) : 2.0f;
    e = getenv("RECOMP_DK_FLIP_Y");      g_dk.flip_y = (e && e[0] == '1');
    e = getenv("RECOMP_DK_TILED_CACHE"); g_dk.tiled_cache_on = !(e && e[0] == '0');
    e = getenv("RECOMP_DK_Z_COMPRESS");  g_dk.z_compress_on = !(e && e[0] == '0');
    e = getenv("RECOMP_DK_SVBO_AUDIT");  g_dk.svbo_audit = (e && e[0] == '1');
    e = getenv("RECOMP_DK_SWAP_INTERVAL");
    if (e && e[0] && strcmp(e, "auto") != 0) {
        g_dk.swap_interval_auto = 0;
        g_dk.swap_interval = (uint32_t)atoi(e);
    } else {
        /* Default "auto" = 2 (matches MC3's native 30 FPS / 2-vblank cadence,
         * preventing 3-1 VSync hold microstutters on Switch's 60 Hz display;
         * drops to 1 automatically if D3D submits consecutive 1-vblank flips). */
        g_dk.swap_interval_auto = 1;
        g_dk.swap_interval = 2u;
    }
    g_dk.want_swap_interval = g_dk.swap_interval;

    /* 1. Device: OriginUpperLeft + DepthZeroToOne. */
    dkDeviceMakerDefaults(&dm);
    dm.cbDebug = dk_debug_cb;
    g_dk.perf_on = (getenv("MC3_PERF") != NULL);
    dm.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
    g_dk.dev = dkDeviceCreate(&dm);
    if (!g_dk.dev) {
        fprintf(stderr, "  [DK] dkDeviceCreate failed\n");
        g_dk.failed = 1;
        return 0;
    }

    /* 2. Queue with Zcull and generous 1 MiB GPFIFO / 128 KiB flush threshold (thug2-nx). */
    dkQueueMakerDefaults(&qm, g_dk.dev);
    qm.flags = DkQueueFlags_Graphics | DkQueueFlags_MediumPrio | DkQueueFlags_EnableZcull;
    qm.commandMemorySize = 1u << 20;
    qm.flushThreshold = 128u << 10;
    g_dk.queue = dkQueueCreate(&qm);
    if (!g_dk.queue) {
        fprintf(stderr, "  [DK] dkQueueCreate failed\n");
        g_dk.failed = 1;
        return 0;
    }

    /* 3. Large DkMemBlock allocations (log before each: deko3d aborts on failure). */
    fprintf(stderr, "  [DK] applet=%d alloc code=%uK desc=%uK cmd=%uK ubo=16K upload=%uK img=%uK\n",
            (int)appletGetAppletType(),
            DK_CODE_MEM_SZ >> 10, DK_DESC_MEM_SZ >> 10, DK_CMD_MEM_SZ >> 10,
            DK_UPLOAD_MEM_SZ >> 10, DK_IMG_POOL_SZ >> 10);
    fflush(stderr);
    dkMemBlockMakerDefaults(&mm, g_dk.dev, DK_CODE_MEM_SZ);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    g_dk.code_mem = dkMemBlockCreate(&mm);

    dkMemBlockMakerDefaults(&mm, g_dk.dev, DK_DESC_MEM_SZ);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    g_dk.desc_mem = dkMemBlockCreate(&mm);

    dkMemBlockMakerDefaults(&mm, g_dk.dev, DK_CMD_MEM_SZ);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    g_dk.cmd_mem = dkMemBlockCreate(&mm);

    dkMemBlockMakerDefaults(&mm, g_dk.dev, 0x4000u);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit;
    g_dk.ubo_mem = dkMemBlockCreate(&mm);

    dkMemBlockMakerDefaults(&mm, g_dk.dev, DK_SVBO_MEM_SZ);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    g_dk.svbo_mem = dkMemBlockCreate(&mm);
    if (g_dk.svbo_mem) {
        g_dk.svbo_cpu = (uint8_t *)dkMemBlockGetCpuAddr(g_dk.svbo_mem);
        g_dk.svbo_gpu = dkMemBlockGetGpuAddr(g_dk.svbo_mem);
    }

    if (!g_dk.code_mem || !g_dk.desc_mem || !g_dk.cmd_mem || !g_dk.ubo_mem ||
        !dk_upload_init(&g_dk.upload, g_dk.dev, DK_UPLOAD_MEM_SZ, DK_FRAMES) ||
        !dk_img_pool_init(&g_dk.img_pool, g_dk.dev, DK_IMG_POOL_SZ)) {
        fprintf(stderr, "  [DK] MemBlock allocation failed\n");
        g_dk.failed = 1;
        return 0;
    }

    {
        DkGpuAddr base = dkMemBlockGetGpuAddr(g_dk.ubo_mem);
        g_dk.ubo_vs_gpu  = base + 0x0000u;
        g_dk.ubo_vsc_gpu = base + 0x0400u;
        g_dk.ubo_fs_gpu  = base + 0x1000u;
        g_dk.ubo_fix_gpu = base + 0x1400u;
    }

    /* 4. Descriptor sets, texture cache & surface cache. */
    {
        uint32_t img_sz = align_up(DK_MAX_IMG_DESCS * 32u, DK_IMAGE_DESCRIPTOR_ALIGNMENT);
        if (!dk_tex_cache_init(&g_dk.tex, g_dk.dev, &g_dk.img_pool, g_dk.desc_mem, 0, img_sz)) {
            fprintf(stderr, "  [DK] dk_tex_cache_init failed\n");
            g_dk.failed = 1;
            return 0;
        }
    }
    dk_surf_cache_init(&g_dk.surf, g_dk.dev, &g_dk.img_pool, g_dk.tex,
                       g_dk.scale, g_dk.small_scale, g_dk.square, g_dk.z_compress_on);
    g_dk.white_handle = dkMakeTextureHandle(dk_tex_white_desc(g_dk.tex),
                                            dk_tex_default_sampler(g_dk.tex));
    g_dk.black_cube_handle = dkMakeTextureHandle(dk_tex_black_cube_desc(g_dk.tex),
                                                 dk_tex_default_sampler(g_dk.tex));
    memset(g_dk.const_attribs, 0, sizeof(g_dk.const_attribs));
    for (i = 0; i < NV2A_RAW_ATTRS; i++) {
        g_dk.const_attribs[i].bufferId = 0u;
        g_dk.const_attribs[i].offset = i * 16u;
        g_dk.const_attribs[i].size = DkVtxAttribSize_4x32;
        g_dk.const_attribs[i].type = DkVtxAttribType_Float;
    }

    /* 5. Precompiled DKSH shader pack. */
    e = getenv("RECOMP_DK_PACK");
    if (e && *e)
        snprintf(pack_path, sizeof pack_path, "%s", e);
    else
        snprintf(pack_path, sizeof pack_path, "sdmc:/switch/%s/shaders/mc3dub.dkpk", XBOXRECOMP_APP_NAME);
    snprintf(miss_path, sizeof miss_path, "sdmc:/switch/%s/progcache_missing.bin", XBOXRECOMP_APP_NAME);
    dk_shader_cache_init(&g_dk.sh, g_dk.code_mem, pack_path, miss_path);
    g_dk.vs_fixed_sh = dk_shader_get(g_dk.sh, dk_game_vs_fixed_key(), DK_STAGE_VERTEX);

    /* 6. Command buffer with overflow callback (cbAddMem). */
    dkCmdBufMakerDefaults(&cbm, g_dk.dev);
    cbm.userData = &g_dk;
    cbm.cbAddMem = dk_cmd_add_mem;
    g_dk.cb = dkCmdBufCreate(&cbm);
    if (!g_dk.cb) {
        fprintf(stderr, "  [DK] dkCmdBufCreate failed\n");
        g_dk.failed = 1;
        return 0;
    }

    /* 7. Swapchain on NWindow (720p handheld / 1080p docked, transform=0). */
    {
        NWindow *nwin = nwindowGetDefault();
        fprintf(stderr, "  [DK] nwindow initial transform=%u sticky=%u flip_y=%d mode=%s\n",
                nwin ? nwin->transform : 0u,
                nwin ? nwin->sticky_transform : 0u,
                g_dk.flip_y, g_dk.docked ? "docked" : "handheld");
    }
    if (!dk_create_swapchain(g_dk.fb_w, g_dk.fb_h)) {
        g_dk.failed = 1;
        return 0;
    }

    /* 8. Fill-steady 1x1 ping-pong images. */
    if (g_dk.steady_on) {
        DkImageLayoutMaker slm;
        DkImageLayout sl;
        dkImageLayoutMakerDefaults(&slm, g_dk.dev);
        slm.type = DkImageType_2D;
        slm.format = DkImageFormat_RGBA8_Unorm;
        slm.flags = DkImageFlags_UsageRender;
        slm.dimensions[0] = 1;
        slm.dimensions[1] = 1;
        dkImageLayoutInitialize(&sl, &slm);
        for (i = 0; i < 2; i++) {
            uint32_t off = dk_img_pool_alloc(&g_dk.img_pool,
                (uint32_t)dkImageLayoutGetSize(&sl), dkImageLayoutGetAlignment(&sl));
            dkImageInitialize(&g_dk.steady_img[i], &sl, g_dk.img_pool.mem, off);
            dkImageViewDefaults(&g_dk.steady_view[i], &g_dk.steady_img[i]);
            g_dk.steady_desc[i] = dk_tex_alloc_desc(g_dk.tex);
            dk_tex_write_img_desc(g_dk.tex, g_dk.steady_desc[i], &g_dk.steady_view[i]);
        }
    }

    g_dk.inited = 1;
    fprintf(stderr, "  [DK] native Deko3D ready (%s %ux%u, scale=%g%s small=%g sq=%d fxaa=%d sharp=%g trim=%d rtedge=%d cube=%d tile=%d zcomp=%d swap=%u%s)\n",
            g_dk.docked ? "docked" : "handheld", g_dk.fb_w, g_dk.fb_h,
            g_dk.scale, g_dk.scale_auto ? "(auto)" : "", g_dk.small_scale, g_dk.square,
            g_dk.fxaa_on, g_dk.sharpen, g_dk.edge_trim, g_dk.rt_edge_on, g_dk.cube_on,
            g_dk.tiled_cache_on, g_dk.z_compress_on, g_dk.swap_interval,
            g_dk.swap_interval_auto ? "(auto)" : "");
    return 1;
}

/* ── Fixed-pass helpers ────────────────────────────────────────────── */

static void draw_fullscreen_rect(const DkShader *fs, int vx, int vy, uint32_t vw, uint32_t vh,
                                 const DkFixedUniforms *u,
                                 const DkResHandle *handles, uint32_t nhandles)
{
    const DkShader *vs = dk_shader_fixed(g_dk.sh, DK_SH_VS_FULLSCREEN, DK_STAGE_VERTEX);
    const DkShader *shaders[2];
    DkViewport vp = { (float)vx, (float)vy, (float)vw, (float)vh, 0.0f, 1.0f };
    DkScissor sc = { (uint32_t)(vx < 0 ? 0 : vx), (uint32_t)(vy < 0 ? 0 : vy), vw, vh };
    DkRasterizerState rs;
    DkDepthStencilState ds;
    DkColorState cs;
    DkColorWriteState cw;

    if (!vs || !fs || vw == 0 || vh == 0)
        return;
    shaders[0] = vs;
    shaders[1] = fs;

    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = 0;
    ds.depthWriteEnable = 0;
    dkColorStateDefaults(&cs);
    dkColorWriteStateDefaults(&cw);

    dkCmdBufSetViewports(g_dk.cb, 0, &vp, 1);
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
    dkCmdBufBindRasterizerState(g_dk.cb, &rs);
    dkCmdBufBindDepthStencilState(g_dk.cb, &ds);
    dkCmdBufBindColorState(g_dk.cb, &cs);
    dkCmdBufBindColorWriteState(g_dk.cb, &cw);
    dkCmdBufBindShaders(g_dk.cb, DkStageFlag_Vertex | DkStageFlag_Fragment, shaders, 2);
    if (u) {
        DkGpuAddr gpu = upload_ubo(u, sizeof(*u), g_dk.ubo_fix_gpu);
        dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Fragment, DK_UBO_FIXED, gpu, sizeof(*u));
    }
    if (nhandles > 0)
        dkCmdBufBindTextures(g_dk.cb, DkStage_Fragment, 0, handles, nhandles);
    dkCmdBufDraw(g_dk.cb, DkPrimitive_Triangles, 3, 1, 0, 0);
    invalidate_gpu_state();
}

static void draw_fullscreen_pass(const DkShader *fs, uint32_t w, uint32_t h,
                                 const DkFixedUniforms *u,
                                 const DkResHandle *handles, uint32_t nhandles)
{
    draw_fullscreen_rect(fs, 0, 0, w, h, u, handles, nhandles);
}

/* Present pass using fixed:vs_present (evaluates fill/steady/flipy/crop once per
 * vertex instead of per pixel in fs_present_fxaa / fs_present_fast). */
static void draw_present_rect(const DkShader *vs, const DkShader *fs,
                              int vx, int vy, uint32_t vw, uint32_t vh,
                              const DkFixedUniforms *u,
                              DkResHandle tex_h, DkResHandle state_h)
{
    const DkShader *shaders[2] = { vs, fs };
    DkViewport vp = { (float)vx, (float)vy, (float)vw, (float)vh, 0.0f, 1.0f };
    DkScissor sc = { (uint32_t)(vx < 0 ? 0 : vx), (uint32_t)(vy < 0 ? 0 : vy), vw, vh };
    DkRasterizerState rs;
    DkDepthStencilState ds;
    DkColorState cs;
    DkColorWriteState cw;

    if (!vs || !fs || vw == 0 || vh == 0)
        return;

    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = 0;
    ds.depthWriteEnable = 0;
    dkColorStateDefaults(&cs);
    dkColorWriteStateDefaults(&cw);

    dkCmdBufSetViewports(g_dk.cb, 0, &vp, 1);
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
    dkCmdBufBindRasterizerState(g_dk.cb, &rs);
    dkCmdBufBindDepthStencilState(g_dk.cb, &ds);
    dkCmdBufBindColorState(g_dk.cb, &cs);
    dkCmdBufBindColorWriteState(g_dk.cb, &cw);
    dkCmdBufBindShaders(g_dk.cb, DkStageFlag_Vertex | DkStageFlag_Fragment, shaders, 2);
    if (u) {
        DkGpuAddr gpu = upload_ubo(u, sizeof(*u), g_dk.ubo_fix_gpu);
        dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Vertex, DK_UBO_FIXED, gpu, sizeof(*u));
        dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Fragment, DK_UBO_FIXED, gpu, sizeof(*u));
    }
    dkCmdBufBindTextures(g_dk.cb, DkStage_Vertex, 0, &state_h, 1);
    dkCmdBufBindTextures(g_dk.cb, DkStage_Fragment, 0, &tex_h, 1);
    dkCmdBufDraw(g_dk.cb, DkPrimitive_Triangles, 3, 1, 0, 0);
    invalidate_gpu_state();
}

static void color_to_depth_pass(const DkSurf *cs, DkSurf *zs)
{
    const DkShader *vs = dk_shader_fixed(g_dk.sh, DK_SH_VS_FULLSCREEN, DK_STAGE_VERTEX);
    const DkShader *fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_COLOR_TO_DEPTH, DK_STAGE_FRAGMENT);
    const DkShader *shaders[2];
    DkViewport vp = { 0.0f, 0.0f, (float)zs->pw, (float)zs->ph, 0.0f, 1.0f };
    DkScissor sc = { 0, 0, zs->pw, zs->ph };
    DkRasterizerState rs;
    DkDepthStencilState ds;
    DkColorWriteState cw;
    DkResHandle h;

    if (!vs || !fs)
        return;
    shaders[0] = vs;
    shaders[1] = fs;

    sync_gpu_caches(0, (int32_t)(cs->drawn_seq - g_dk.img_sync_seq) > 0);
    dkCmdBufBindRenderTargets(g_dk.cb, NULL, 0, &zs->depth_view);
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = 1;
    ds.depthWriteEnable = 1;
    ds.depthCompareOp = DkCompareOp_Always;
    dkColorWriteStateDefaults(&cw);
    dkColorWriteStateSetMask(&cw, 0, 0);

    dkCmdBufSetViewports(g_dk.cb, 0, &vp, 1);
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
    dkCmdBufBindRasterizerState(g_dk.cb, &rs);
    dkCmdBufBindDepthStencilState(g_dk.cb, &ds);
    dkCmdBufBindColorWriteState(g_dk.cb, &cw);
    dkCmdBufBindShaders(g_dk.cb, DkStageFlag_Vertex | DkStageFlag_Fragment, shaders, 2);
    h = dkMakeTextureHandle(cs->desc_id, dk_tex_default_sampler(g_dk.tex));
    dkCmdBufBindTextures(g_dk.cb, DkStage_Fragment, 0, &h, 1);
    dkCmdBufDraw(g_dk.cb, DkPrimitive_Triangles, 3, 1, 0, 0);
    g_dk.pending_render = 1;
    invalidate_gpu_state();
    g_dk.stat_cz_loads++;
}

static uint32_t zconv_pass(const DkSurf *zs, int abgr, int *out_rendered)
{
    const DkShader *fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_ZCONV, DK_STAGE_FRAGMENT);
    const DkImageView *cv;
    DkResHandle h;
    uint32_t zw, zh;

    if (out_rendered)
        *out_rendered = 0;
    if (!fs || !zs->is_depth)
        return dk_tex_white_desc(g_dk.tex);

    /* zconv is consumed by MC3's 384x240 depth-blur / headlight pass: rendering
     * at logical size (e.g. 768x480) keeps 2x oversampling over 384x240 while
     * saving 2.25x fillrate at 720p and 5.4x fillrate at 1080p. */
    zw = (zs->lw && zs->lw < zs->pw) ? zs->lw : zs->pw;
    zh = (zs->lh && zs->lh < zs->ph) ? zs->lh : zs->ph;

    /* Single canonical pass (mid, lo, 0, hi) with ARGB and ABGR hardware view
     * swizzles: eliminates duplicate 768x480 ResolveDepthValues + zconv passes. */
    if (g_dk.zconv_desc_argb && g_dk.zconv_va == zs->va && g_dk.zconv_seq == zs->drawn_seq &&
        g_dk.zconv_w == zw && g_dk.zconv_h == zh)
        return abgr ? g_dk.zconv_desc_abgr : g_dk.zconv_desc_argb;

    if (!g_dk.zconv_desc_argb || g_dk.zconv_w != zw || g_dk.zconv_h != zh) {
        DkImageLayoutMaker lm;
        DkImageLayout layout;
        uint32_t off, zsz;
        dkImageLayoutMakerDefaults(&lm, g_dk.dev);
        lm.type = DkImageType_2D;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.flags = DkImageFlags_UsageRender | DkImageFlags_HwCompression;
        lm.dimensions[0] = zw;
        lm.dimensions[1] = zh;
        dk_fix_tile_size(&lm, zh);
        dkImageLayoutInitialize(&layout, &lm);
        zsz = (uint32_t)dkImageLayoutGetSize(&layout);
        if (g_dk.zconv_bytes > 0)
            dk_img_pool_defer_free(&g_dk.img_pool, g_dk.zconv_off, g_dk.zconv_bytes);
        off = dk_img_pool_alloc(&g_dk.img_pool, zsz, dkImageLayoutGetAlignment(&layout));
        if (off == UINT32_MAX) {
            g_dk.zconv_bytes = 0;
            return dk_tex_white_desc(g_dk.tex);
        }
        g_dk.zconv_off = off;
        g_dk.zconv_bytes = zsz;
        dkImageInitialize(&g_dk.zconv_img, &layout, g_dk.img_pool.mem, off);
        dkImageViewDefaults(&g_dk.zconv_view, &g_dk.zconv_img);
        dkImageViewDefaults(&g_dk.zconv_view_abgr, &g_dk.zconv_img);
        g_dk.zconv_view_abgr.swizzle[0] = DkImageSwizzle_Zero;
        g_dk.zconv_view_abgr.swizzle[1] = DkImageSwizzle_Green;
        g_dk.zconv_view_abgr.swizzle[2] = DkImageSwizzle_Red;
        g_dk.zconv_view_abgr.swizzle[3] = DkImageSwizzle_Alpha;
        if (!g_dk.zconv_desc_argb)
            g_dk.zconv_desc_argb = dk_tex_alloc_desc(g_dk.tex);
        if (!g_dk.zconv_desc_abgr)
            g_dk.zconv_desc_abgr = dk_tex_alloc_desc(g_dk.tex);
        dk_tex_write_img_desc(g_dk.tex, g_dk.zconv_desc_argb, &g_dk.zconv_view);
        dk_tex_write_img_desc(g_dk.tex, g_dk.zconv_desc_abgr, &g_dk.zconv_view_abgr);
        g_dk.zconv_w = zw;
        g_dk.zconv_h = zh;
    }

    if (g_dk.z_compress_on) {
        /* Decompress Maxwell Z24S8 tiles before sampling depth via the texture unit. */
        dkCmdBufBindRenderTargets(g_dk.cb, NULL, 0, &zs->depth_view);
        dkCmdBufResolveDepthValues(g_dk.cb);
        g_dk.pending_render = 1;
        sync_gpu_caches(0, 1);
    } else {
        sync_gpu_caches(0, (int32_t)(zs->drawn_seq - g_dk.img_sync_seq) > 0);
    }
    cv = &g_dk.zconv_view;
    dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, NULL);
    dkCmdBufDiscardColor(g_dk.cb, 0);
    h = dkMakeTextureHandle(zs->z_desc_id, dk_tex_default_sampler(g_dk.tex));
    draw_fullscreen_pass(fs, zw, zh, NULL, &h, 1);
    g_dk.pending_render = 1;
    if (out_rendered)
        *out_rendered = 1;
    g_dk.zconv_va = zs->va;
    g_dk.zconv_seq = zs->drawn_seq;
    g_dk.stat_zconv++;
    return abgr ? g_dk.zconv_desc_abgr : g_dk.zconv_desc_argb;
}

/* RECOMP_GL_RT_EDGE=1: clamp sampled render target's right/bottom unused strip
 * (e.g. 720 drawn columns in a 768-wide Remix frame) so speed blur never smears
 * black/garbage from outside the logical clip. */
static void rt_edge_fill(DkSurf *rt, uint32_t w, uint32_t h)
{
    uint32_t sx, sy;
    if (!g_dk.rt_edge_on || rt->edge_seq == rt->drawn_seq ||
        (w >= rt->w && h >= rt->h) || rt->aa_sx > 1u || rt->aa_sy > 1u)
        return;
    rt->edge_seq = rt->drawn_seq;
    sx = w < rt->w ? to_stored(w, rt->pw, rt->w) : rt->pw;
    sy = h < rt->h ? to_stored(h, rt->ph, rt->h) : rt->ph;
    if (!sx || !sy || (sx >= rt->pw && sy >= rt->ph))
        return;
    if (g_dk.pending_render || g_dk.pending_transfer)
        emit_barrier(DkBarrier_Full, DkInvalidateFlags_Image);
    if (sx < rt->pw) {
        DkImageRect sr = { sx - 1u, 0, 0, 1u, sy, 1 };
        DkImageRect dr = { sx, 0, 0, rt->pw - sx, sy, 1 };
        dkCmdBufBlitImage(g_dk.cb, &rt->color_view, &sr, &rt->color_view, &dr,
                          DkBlitFlag_FilterNearest, 0);
    }
    if (sy < rt->ph) {
        DkImageRect sr = { 0, sy - 1u, 0, rt->pw, 1u, 1 };
        DkImageRect dr = { 0, sy, 0, rt->pw, rt->ph - sy, 1 };
        dkCmdBufBlitImage(g_dk.cb, &rt->color_view, &sr, &rt->color_view, &dr,
                          DkBlitFlag_FilterNearest, 0);
    }
    g_dk.pending_transfer = 1;
}

/* Assemble a dynamic 6-face reflection cubemap from rendered surfaces (matching nv2a_vk.c). */
static uint32_t cube_from_surfaces(uint32_t va, uint32_t w, uint32_t h,
                                   uint32_t face, DkSurf *faces[6])
{
    DkCube *c = NULL;
    uint32_t f, size = 0, i;
    int copied = 0;

    for (f = 0; f < 6u; f++) {
        if (faces[f]) {
            uint32_t s = to_stored(w, faces[f]->pw, faces[f]->w);
            if (s > size) size = s;
        }
    }
    if (!size)
        return dk_tex_black_cube_desc(g_dk.tex);

    for (i = 0; i < DK_MAX_CUBES; i++) {
        if (g_dk.cubes[i].desc_id && g_dk.cubes[i].va == va && g_dk.cubes[i].w == w &&
            g_dk.cubes[i].h == h && g_dk.cubes[i].face == face && g_dk.cubes[i].size == size) {
            c = &g_dk.cubes[i];
            break;
        }
    }
    if (!c) {
        DkImageLayoutMaker lm;
        DkImageLayout layout;
        uint32_t sz, off;
        for (i = 0; i < DK_MAX_CUBES; i++) {
            if (!c || !g_dk.cubes[i].desc_id ||
                (c->desc_id && g_dk.cubes[i].used < c->used))
                c = &g_dk.cubes[i];
        }
        if (c->img_bytes > 0)
            dk_img_pool_defer_free(&g_dk.img_pool, c->img_off, c->img_bytes);
        {
            uint32_t keep_desc = c->desc_id;
            memset(c, 0, sizeof(*c));
            c->desc_id = keep_desc ? keep_desc : dk_tex_alloc_desc(g_dk.tex);
        }
        dkImageLayoutMakerDefaults(&lm, g_dk.dev);
        lm.type = DkImageType_Cubemap;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
        lm.dimensions[0] = size;
        lm.dimensions[1] = size;
        lm.dimensions[2] = 6;
        lm.mipLevels = 1;
        dk_fix_tile_size(&lm, size);
        dkImageLayoutInitialize(&layout, &lm);
        sz = (uint32_t)dkImageLayoutGetSize(&layout);
        off = dk_img_pool_alloc(&g_dk.img_pool, sz, dkImageLayoutGetAlignment(&layout));
        if (off == UINT32_MAX)
            return dk_tex_black_cube_desc(g_dk.tex);
        c->img_off = off;
        c->img_bytes = sz;
        dkImageInitialize(&c->img, &layout, g_dk.img_pool.mem, off);
        dkImageViewDefaults(&c->view, &c->img);
        dk_tex_write_img_desc(g_dk.tex, c->desc_id, &c->view);
        c->va = va; c->w = w; c->h = h; c->face = face; c->size = size;
        /* Clear all 6 faces to black once so unrendered faces never contain garbage. */
        {
            DkScissor sc = { 0, 0, size, size };
            dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
            for (f = 0; f < 6u; f++) {
                DkImageView fv = c->view;
                const DkImageView *p = &fv;
                fv.type = DkImageType_2D;
                fv.layerOffset = (uint16_t)f;
                fv.layerCount = 1;
                dkCmdBufBindRenderTargets(g_dk.cb, &p, 1, NULL);
                dkCmdBufClearColorFloat(g_dk.cb, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
            }
            g_dk.pending_render = 1;
            invalidate_gpu_state();
        }
    }
    c->used = g_dk.frame_id;
    for (f = 0; f < 6u; f++) {
        DkSurf *sf = faces[f];
        DkImageView dst_v;
        DkImageRect sr, dr;
        uint32_t sw, sh;
        if (!sf || (c->src[f] == sf && c->gen[f] == sf->drawn_seq))
            continue;
        if (!copied) {
            if (g_dk.pending_render || g_dk.pending_transfer)
                emit_barrier(DkBarrier_Full, DkInvalidateFlags_Image);
            copied = 1;
        }
        sw = to_stored(w, sf->pw, sf->w);
        sh = to_stored(h, sf->ph, sf->h);
        if (sw > sf->pw) sw = sf->pw;
        if (sh > sf->ph) sh = sf->ph;
        if (!sw || !sh) continue;
        sr.x = 0; sr.y = 0; sr.z = 0; sr.width = sw; sr.height = sh; sr.depth = 1;
        dr.x = 0; dr.y = 0; dr.z = 0; dr.width = size; dr.height = size; dr.depth = 1;
        dst_v = c->view;
        dst_v.type = DkImageType_2D;
        dst_v.layerOffset = (uint16_t)f;
        dst_v.layerCount = 1;
        dkCmdBufBlitImage(g_dk.cb, &sf->color_view, &sr, &dst_v, &dr,
                          DkBlitFlag_FilterLinear, 0);
        c->src[f] = sf;
        c->gen[f] = sf->drawn_seq;
    }
    if (copied)
        g_dk.pending_transfer = 1;
    return c->desc_id;
}

static void movie_gpu_update(uint32_t tex_fmt)
{
    uint32_t mw, mh, cw, ch;
    const DkShader *fs;
    const DkImageView *cv;
    DkFixedUniforms u;
    DkResHandle hs[3];

    pthread_mutex_lock(&g_mv_lock);
    if (!g_mv.active || !g_mv.dirty || !g_mv.y) {
        pthread_mutex_unlock(&g_mv_lock);
        return;
    }
    mw = g_mv.w;
    mh = g_mv.h;
    cw = mw / 2u;
    ch = mh / 2u;
    if (g_mv.alloc_w != mw || g_mv.alloc_h != mh) {
        DkImageLayoutMaker lm;
        DkImageLayout ly, lc, lo;
        uint32_t ow = (uint32_t)((float)mw * g_dk.movie_scale + 0.5f);
        uint32_t oh = (uint32_t)((float)mh * g_dk.movie_scale + 0.5f);
        uint32_t sy, sc, so, oy, ou, ov, oo;
        if (ow > 2560u) ow = 2560u;
        if (oh > 1440u) oh = 1440u;

        dkImageLayoutMakerDefaults(&lm, g_dk.dev);
        lm.type = DkImageType_2D;
        lm.format = DkImageFormat_R8_Unorm;
        lm.dimensions[0] = mw; lm.dimensions[1] = mh;
        dkImageLayoutInitialize(&ly, &lm);
        lm.dimensions[0] = cw; lm.dimensions[1] = ch;
        dkImageLayoutInitialize(&lc, &lm);
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.flags = DkImageFlags_UsageRender | DkImageFlags_HwCompression;
        lm.dimensions[0] = ow; lm.dimensions[1] = oh;
        dkImageLayoutInitialize(&lo, &lm);

        sy = (uint32_t)dkImageLayoutGetSize(&ly);
        sc = (uint32_t)dkImageLayoutGetSize(&lc);
        so = (uint32_t)dkImageLayoutGetSize(&lo);
        if (g_mv.sz_y)   dk_img_pool_defer_free(&g_dk.img_pool, g_mv.off_y, g_mv.sz_y);
        if (g_mv.sz_u)   dk_img_pool_defer_free(&g_dk.img_pool, g_mv.off_u, g_mv.sz_u);
        if (g_mv.sz_v)   dk_img_pool_defer_free(&g_dk.img_pool, g_mv.off_v, g_mv.sz_v);
        if (g_mv.sz_out) dk_img_pool_defer_free(&g_dk.img_pool, g_mv.off_out, g_mv.sz_out);
        g_mv.sz_y = g_mv.sz_u = g_mv.sz_v = g_mv.sz_out = 0;
        oy = dk_img_pool_alloc(&g_dk.img_pool, sy, dkImageLayoutGetAlignment(&ly));
        ou = dk_img_pool_alloc(&g_dk.img_pool, sc, dkImageLayoutGetAlignment(&lc));
        ov = dk_img_pool_alloc(&g_dk.img_pool, sc, dkImageLayoutGetAlignment(&lc));
        oo = dk_img_pool_alloc(&g_dk.img_pool, so, dkImageLayoutGetAlignment(&lo));
        if (oy == UINT32_MAX || ou == UINT32_MAX || ov == UINT32_MAX || oo == UINT32_MAX) {
            fprintf(stderr, "  [DK-MV] out of image pool for movie %ux%u -> %ux%u\n", mw, mh, ow, oh);
            if (oy != UINT32_MAX) dk_img_pool_defer_free(&g_dk.img_pool, oy, sy);
            if (ou != UINT32_MAX) dk_img_pool_defer_free(&g_dk.img_pool, ou, sc);
            if (ov != UINT32_MAX) dk_img_pool_defer_free(&g_dk.img_pool, ov, sc);
            if (oo != UINT32_MAX) dk_img_pool_defer_free(&g_dk.img_pool, oo, so);
            pthread_mutex_unlock(&g_mv_lock);
            return;
        }
        g_mv.off_y = oy; g_mv.sz_y = sy;
        g_mv.off_u = ou; g_mv.sz_u = sc;
        g_mv.off_v = ov; g_mv.sz_v = sc;
        g_mv.off_out = oo; g_mv.sz_out = so;
        dkImageInitialize(&g_mv.img_y, &ly, g_dk.img_pool.mem, oy);
        dkImageInitialize(&g_mv.img_u, &lc, g_dk.img_pool.mem, ou);
        dkImageInitialize(&g_mv.img_v, &lc, g_dk.img_pool.mem, ov);
        dkImageInitialize(&g_mv.out_img, &lo, g_dk.img_pool.mem, oo);
        dkImageViewDefaults(&g_mv.view_y, &g_mv.img_y);
        dkImageViewDefaults(&g_mv.view_u, &g_mv.img_u);
        dkImageViewDefaults(&g_mv.view_v, &g_mv.img_v);
        dkImageViewDefaults(&g_mv.out_view, &g_mv.out_img);
        if (!g_mv.desc_y) g_mv.desc_y = dk_tex_alloc_desc(g_dk.tex);
        if (!g_mv.desc_u) g_mv.desc_u = dk_tex_alloc_desc(g_dk.tex);
        if (!g_mv.desc_v) g_mv.desc_v = dk_tex_alloc_desc(g_dk.tex);
        if (!g_mv.out_desc) g_mv.out_desc = dk_tex_alloc_desc(g_dk.tex);
        dk_tex_write_img_desc(g_dk.tex, g_mv.desc_y, &g_mv.view_y);
        dk_tex_write_img_desc(g_dk.tex, g_mv.desc_u, &g_mv.view_u);
        dk_tex_write_img_desc(g_dk.tex, g_mv.desc_v, &g_mv.view_v);
        dk_tex_write_img_desc(g_dk.tex, g_mv.out_desc, &g_mv.out_view);
        g_mv.alloc_w = mw;
        g_mv.alloc_h = mh;
        fprintf(stderr, "  [DK-MV] alloc movie %ux%u -> %ux%u descs=%u/%u/%u/%u alpha=%g\n",
                mw, mh, ow, oh, g_mv.desc_y, g_mv.desc_u, g_mv.desc_v, g_mv.out_desc, g_mv.alpha);
    }

    dk_tex_upload_r8(g_dk.cb, &g_dk.upload, &g_mv.view_y, g_mv.y, mw, mh, (uint32_t)g_mv.ys);
    dk_tex_upload_r8(g_dk.cb, &g_dk.upload, &g_mv.view_u, g_mv.u, cw, ch, (uint32_t)g_mv.us);
    dk_tex_upload_r8(g_dk.cb, &g_dk.upload, &g_mv.view_v, g_mv.v, cw, ch, (uint32_t)g_mv.vs);
    g_dk.pending_transfer = 1;

    memset(&u, 0, sizeof(u));
    memcpy(u.p0, &g_mv.m[0], 16);
    memcpy(u.p1, &g_mv.m[4], 16);
    memcpy(u.p2, &g_mv.m[8], 16);
    u.p3[0] = (float)mw * g_dk.movie_scale;
    u.p3[1] = (float)mh * g_dk.movie_scale;
    u.p3[2] = (float)mw;
    u.p3[3] = (float)mh;
    u.p4[0] = (tex_fmt == 0x1Eu) ? 1.0f : g_mv.alpha;
    g_mv.dirty = 0;
    g_mv.shown = 1;
    pthread_mutex_unlock(&g_mv_lock);

    fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_MOVIE_YUV, DK_STAGE_FRAGMENT);
    if (!fs)
        return;
    sync_gpu_caches(1, 0);
    cv = &g_mv.out_view;
    dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, NULL);
    dkCmdBufDiscardColor(g_dk.cb, 0);
    {
        uint32_t s_lin = dk_tex_default_sampler(g_dk.tex);
        hs[0] = dkMakeTextureHandle(g_mv.desc_y, s_lin);
        hs[1] = dkMakeTextureHandle(g_mv.desc_u, s_lin);
        hs[2] = dkMakeTextureHandle(g_mv.desc_v, s_lin);
    }
    draw_fullscreen_pass(fs, (uint32_t)u.p3[0], (uint32_t)u.p3[1], &u, hs, 3);
    g_dk.pending_render = 1;
    emit_barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
}

/* ── Helpers for NV2A registers, uniforms, shaders ─────────────────── */

static inline uint32_t dk_zmax_of(const uint32_t *r)
{
    return (((r[0x208 / 4] >> 4) & 0xFu) == 1u) ? 0xFFFFu : 0xFFFFFFu;
}

static void build_psh_key(const uint32_t *r, Nv2aPshKey *k)
{
    int i;
    for (i = 0; i < 8; i++) {
        k->color_icw[i] = r[0xAC0 / 4 + i];
        k->color_ocw[i] = r[0x1E40 / 4 + i];
        k->alpha_icw[i] = r[0x260 / 4 + i];
        k->alpha_ocw[i] = r[0xAA0 / 4 + i];
    }
    k->control = r[0x1E60 / 4];
    k->final0 = r[0x288 / 4];
    k->final1 = r[0x28C / 4];
    k->shader_program = r[0x1E70 / 4];
    k->other_input = r[0x1E78 / 4];
    dk_canonicalize_psh_words((uint32_t *)k);
}

static inline uint32_t fast_psh_hash(const Nv2aPshKey *k)
{
    const uint32_t *w = (const uint32_t *)k;
    uint32_t h = 2166136261u;
    uint32_t n = (uint32_t)(sizeof(*k) / 4u), i;
    for (i = 0; i < n; i++)
        h = (h ^ w[i]) * 16777619u;
    return h ^ (h >> 16);
}

static void fill_vs_ubo(const Nv2aRawBatch *b, const DkSurf *cs, DkVsUniforms *u)
{
    const uint32_t *r = b->regs;
    float sx = (float)cs->pw / (float)cs->w;
    float sy = (float)cs->ph / (float)cs->h;

    memset(u, 0, sizeof(*u));
    u->u_surf[0] = 2.0f / (float)cs->w;
    u->u_surf[1] = 2.0f / (float)cs->h;
    u->u_surf[2] = 1.0f / (float)dk_zmax_of(r);
    u->u_surf[3] = 0.5f - 0.5f / sx;
    u->u_aa[0] = b->aa_sx > 0.0f ? b->aa_sx : 1.0f;
    u->u_aa[1] = b->aa_sy > 0.0f ? b->aa_sy : 1.0f;
    u->u_aa[2] = 0.5f - 0.5f / sy;
    u->u_aa[3] = (float)b->xform;

    if (b->xform == 2) {
        /* Vertex programs only read u_surf, u_aa, u_fog0, u_fog1 (skip FFP matrices!). */
        if (r[0x29C / 4]) {
            float mv[16], fp[4];
            nv2a_ffp_fog_uniforms(r, mv, fp, u->u_fog0, u->u_fog1);
        }
        return;
    }

    memcpy(u->u_vpoff, b->vp_offset, 16);
    memcpy(u->u_m, b->composite, 64);
    if (r[0x29C / 4]) {
        float mv[16];
        nv2a_ffp_fog_uniforms(r, mv, u->u_fogplane, u->u_fog0, u->u_fog1);
        memcpy(u->u_mv, mv, sizeof(mv));
    }
    {
        int i, j;
        for (i = 0; i < 4; i++) {
            if (r[(0x420 + i * 4) / 4]) {
                memcpy(u->u_tm[i * 4], &r[(0x6C0 + i * 0x40) / 4], 64);
            } else {
                for (j = 0; j < 4; j++)
                    u->u_tm[i * 4 + j][j] = 1.0f;
            }
        }
    }
}

static void fill_fs_ubo(const uint32_t *r, const Nv2aPshKey *pk,
                        const float tscale[4][2], int sgn_pass, DkFsUniforms *u)
{
    static const float inv255 = 1.0f / 255.0f;
    uint32_t nst = pk->control & 0xFu;
    uint32_t nc0 = (pk->control & (1u << 12)) ? nst : (nst ? 1u : 0u);
    uint32_t nc1 = (pk->control & (1u << 16)) ? nst : (nst ? 1u : 0u);
    uint32_t i, c0, c1, fc0, fc1, fogc;

    if (nc0 > 8u) nc0 = 8u;
    if (nc1 > 8u) nc1 = 8u;
    memset(u, 0, sizeof(*u));
    for (i = 0; i < 4u; i++) {
        u->u_tscale[i][0] = tscale[i][0];
        u->u_tscale[i][1] = tscale[i][1];
    }
    for (i = 0; i < nc0; i++) {
        c0 = r[0xA60 / 4 + i];
        u->u_c0[i][0] = (float)((c0 >> 16) & 0xFFu) * inv255;
        u->u_c0[i][1] = (float)((c0 >> 8)  & 0xFFu) * inv255;
        u->u_c0[i][2] = (float)(c0         & 0xFFu) * inv255;
        u->u_c0[i][3] = (float)((c0 >> 24) & 0xFFu) * inv255;
    }
    for (i = 0; i < nc1; i++) {
        c1 = r[0xA80 / 4 + i];
        u->u_c1[i][0] = (float)((c1 >> 16) & 0xFFu) * inv255;
        u->u_c1[i][1] = (float)((c1 >> 8)  & 0xFFu) * inv255;
        u->u_c1[i][2] = (float)(c1         & 0xFFu) * inv255;
        u->u_c1[i][3] = (float)((c1 >> 24) & 0xFFu) * inv255;
    }
    fc0 = r[0x1E20 / 4];
    fc1 = r[0x1E24 / 4];
    fogc = r[0x2A8 / 4];
    u->u_fc0[0] = (float)((fc0 >> 16) & 0xFFu) * inv255;
    u->u_fc0[1] = (float)((fc0 >> 8)  & 0xFFu) * inv255;
    u->u_fc0[2] = (float)(fc0         & 0xFFu) * inv255;
    u->u_fc0[3] = (float)((fc0 >> 24) & 0xFFu) * inv255;
    u->u_fc1[0] = (float)((fc1 >> 16) & 0xFFu) * inv255;
    u->u_fc1[1] = (float)((fc1 >> 8)  & 0xFFu) * inv255;
    u->u_fc1[2] = (float)(fc1         & 0xFFu) * inv255;
    u->u_fc1[3] = (float)((fc1 >> 24) & 0xFFu) * inv255;
    u->u_fogcolor[0] = (float)(fogc         & 0xFFu) * inv255;
    u->u_fogcolor[1] = (float)((fogc >> 8)  & 0xFFu) * inv255;
    u->u_fogcolor[2] = (float)((fogc >> 16) & 0xFFu) * inv255;
    u->u_fogcolor[3] = (float)((fogc >> 24) & 0xFFu) * inv255;
    {
        uint32_t af = r[0x33C / 4];
        u->u_alpha_func = (r[0x300 / 4] && af) ? (int32_t)af : 0x207;
    }
    u->u_alpha_ref = (float)(r[0x340 / 4] & 0xFFu);
    u->u_sgn = sgn_pass;
}

static void dk_rt_scale(uint32_t w, uint32_t h, uint32_t sw, uint32_t sh,
                        uint32_t aa_sx, uint32_t aa_sy, float scale[2])
{
    uint32_t lw = sw / (aa_sx ? aa_sx : 1u);
    uint32_t lh = sh / (aa_sy ? aa_sy : 1u);
    if (w < lw) scale[0] *= (float)w / (float)lw;
    if (h < lh) scale[1] *= (float)h / (float)lh;
}

static void dk_surface_scissor(const uint32_t *r, const DkSurf *s, DkScissor *sc)
{
    uint32_t ax = s->aa_sx ? s->aa_sx : 1u;
    uint32_t ay = s->aa_sy ? s->aa_sy : 1u;
    uint32_t x0 = (r[0x200 / 4] & 0xFFFFu) * ax;
    uint32_t y0 = (r[0x204 / 4] & 0xFFFFu) * ay;
    uint32_t x1 = x0 + (r[0x200 / 4] >> 16) * ax;
    uint32_t y1 = y0 + (r[0x204 / 4] >> 16) * ay;
    if (x1 > s->w) x1 = s->w;
    if (y1 > s->h) y1 = s->h;
    if (x1 <= x0 || y1 <= y0 || (x0 == 0 && y0 == 0 && x1 == s->w && y1 == s->h)) {
        sc->x = 0; sc->y = 0; sc->width = s->pw; sc->height = s->ph;
        return;
    }
    sc->x = to_stored_ceil(x0, s->pw, s->w);
    sc->y = to_stored_ceil(y0, s->ph, s->h);
    {
        uint32_t px1 = to_stored_ceil(x1, s->pw, s->w);
        uint32_t py1 = to_stored_ceil(y1, s->ph, s->h);
        sc->width = px1 > sc->x ? px1 - sc->x : 1u;
        sc->height = py1 > sc->y ? py1 - sc->y : 1u;
    }
    if (sc->x >= s->pw) sc->x = 0;
    if (sc->y >= s->ph) sc->y = 0;
    if (sc->width == 0 || sc->x + sc->width > s->pw) sc->width = s->pw - sc->x;
    if (sc->height == 0 || sc->y + sc->height > s->ph) sc->height = s->ph - sc->y;
}

/* ── Nv2aBackend callbacks ─────────────────────────────────────────── */

static void dk_clear(const Nv2aSurface *s, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    uint64_t t0;
    DkSurf *cs, *zs = NULL;
    const DkImageView *cv, *zv = NULL;
    DkScissor sc;
    int fresh_c = 0, fresh_z = 0;

    if (!dk_init())
        return;
    t0 = dk_prof_tick();
    cmdbuf_begin_frame();

    cs = dk_surf_get_color(&g_dk.surf, s, s->color_va, g_dk.frame_id, &fresh_c);
    if (!cs)
        return;
    if (fresh_c)
        clear_fresh_color(cs);

    if (rs && rs->zeta_va) {
        zs = dk_surf_get_depth(&g_dk.surf, rs->zeta_va, cs->w, cs->h, cs->aa_sx, cs->aa_sy,
                               cs->pw, cs->ph, g_dk.frame_id, &fresh_z);
        if (zs) {
            if (fresh_z)
                clear_fresh_depth(zs);
            zv = &zs->depth_view;
        }
    }

    cv = &cs->color_view;
    dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, zv);

    /* Honor NV097 SET_CLEAR_RECT_HORIZONTAL/VERTICAL (0x1D98/0x1D9C, matching nv2a_gl.c). */
    sc.x = 0; sc.y = 0; sc.width = cs->pw; sc.height = cs->ph;
    if (g_dk.last_regs) {
        uint32_t hz = g_dk.last_regs[0x1D98 / 4];
        uint32_t vt = g_dk.last_regs[0x1D9C / 4];
        uint32_t ax = cs->aa_sx ? cs->aa_sx : 1u;
        uint32_t ay = cs->aa_sy ? cs->aa_sy : 1u;
        uint32_t x0 = (hz & 0xFFFFu) * ax;
        uint32_t x1 = ((hz >> 16) + 1u) * ax;
        uint32_t y0 = (vt & 0xFFFFu) * ay;
        uint32_t y1 = ((vt >> 16) + 1u) * ay;
        if (x1 > cs->w) x1 = cs->w;
        if (y1 > cs->h) y1 = cs->h;
        if (x1 > x0 && y1 > y0 && (x1 - x0 < cs->w || y1 - y0 < cs->h)) {
            uint32_t px0 = to_stored_ceil(x0, cs->pw, cs->w);
            uint32_t py0 = to_stored_ceil(y0, cs->ph, cs->h);
            uint32_t px1 = to_stored_ceil(x1, cs->pw, cs->w);
            uint32_t py1 = to_stored_ceil(y1, cs->ph, cs->h);
            /* Alpha-only sub-rect clears (e.g. MC3 minimap circular mask clear):
             * guard against 1-ULP Maxwell edge tie-breaking on real Tegra X1
             * without touching RGB or depth. */
            if ((flags & 0xF0u) == 0x80u && !(flags & 0x3u)) {
                if (px0 > 0) px0--;
                if (py0 > 0) py0--;
                if (px1 < cs->pw) px1++;
                if (py1 < cs->ph) py1++;
            }
            if (px1 > px0 && py1 > py0 && px0 < cs->pw && py0 < cs->ph) {
                sc.x = px0;
                sc.y = py0;
                sc.width = (px1 > cs->pw ? cs->pw : px1) - px0;
                sc.height = (py1 > cs->ph ? cs->ph : py1) - py0;
            }
        }
    }
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);

    if (flags & 0xF0u) {
        uint32_t cmask = 0;
        const float inv255 = 1.0f / 255.0f;
        float cr = (float)((argb >> 16) & 0xFFu) * inv255;
        float cg = (float)((argb >> 8)  & 0xFFu) * inv255;
        float cb = (float)(argb         & 0xFFu) * inv255;
        float ca = (float)((argb >> 24) & 0xFFu) * inv255;
        if (flags & 0x10u) cmask |= DkColorMask_R;
        if (flags & 0x20u) cmask |= DkColorMask_G;
        if (flags & 0x40u) cmask |= DkColorMask_B;
        if (flags & 0x80u) cmask |= DkColorMask_A;
        if (cmask)
            dkCmdBufClearColorFloat(g_dk.cb, 0, cmask, cr, cg, cb, ca);
        cs->drawn_seq = ++g_dk.surf.seq;
    }
    if ((flags & 0x3u) && zv) {
        uint32_t zmax = g_dk.last_regs ? dk_zmax_of(g_dk.last_regs) : 0xFFFFFFu;
        uint32_t zraw = (zmax == 0xFFFFu) ? (zstencil & 0xFFFFu) : (zstencil >> 8);
        float z = (float)((double)zraw / (double)zmax);
        uint8_t st = (uint8_t)(zstencil & 0xFFu);
        dkCmdBufClearDepthStencil(g_dk.cb, (flags & 0x1u) != 0, z,
                                  (flags & 0x2u) ? 0xFF : 0x00, st);
        zs->drawn_seq = ++g_dk.surf.seq;
    }
    if (g_dk.upload.off > g_dk.stat_up_peak)
        g_dk.stat_up_peak = g_dk.upload.off;
    g_dk.pending_render = 1;
    invalidate_gpu_state();
    if (cs->w >= 640u && cs->h >= 400u)
        g_dk.last_surf = cs;
    g_dk.stat_clears++;
    if (g_dk.perf_on)
        g_dk.prof_clr += armGetSystemTick() - t0;
}

static void dk_draw_raw(const Nv2aRawBatch *b)
{
    uint64_t t0, t1, t2, t3, t4, t5, t6, t7;
    DkSurf *cs, *zs = NULL, *col_as_z;
    const DkImageView *cv, *zv = NULL;
    int fresh_c = 0, fresh_z = 0;
    Nv2aPshKey pk;
    const DkShader *vs = NULL, *fs = NULL;
    DkRasterizerState rast;
    DkDepthStencilState ds;
    DkColorState col;
    DkColorWriteState cw;
    DkBlendState bl;
    uint8_t sref, smask, swmask;
    float bconst[4];
    uint32_t sgn_eq = 0;
    DkViewport vp;
    DkScissor sc;
    DkVsUniforms vsu;
    DkFsUniforms fsu;
    DkResHandle tex_h[4];
    float tscale[4][2];
    DkVtxAttribState attribs[NV2A_RAW_ATTRS];
    DkVtxBufferState bufs[NV2A_RAW_ATTRS];
    DkBufExtents buf_ext[NV2A_RAW_ATTRS];
    const uint8_t *buf_base[NV2A_RAW_ATTRS];
    uint32_t num_bufs = 0, a, i;
    DkGpuAddr idx_gpu = 0;
    uint32_t sh_prog;
    int need_rt_barrier = 0;

    if (!b || !b->vertex_count || !dk_init())
        return;
    t0 = dk_prof_tick();
    cmdbuf_begin_frame();
    g_dk.last_regs = b->regs;

    /* 1. Surfaces & depth/color-to-depth setup. */
    cs = dk_surf_get_color(&g_dk.surf, &b->surface, b->color_va, g_dk.frame_id, &fresh_c);
    if (!cs)
        return;
    if (fresh_c)
        clear_fresh_color(cs);

    if (b->zeta_va) {
        zs = dk_surf_get_depth(&g_dk.surf, b->zeta_va, cs->w, cs->h, cs->aa_sx, cs->aa_sy,
                               cs->pw, cs->ph, g_dk.frame_id, &fresh_z);
        if (zs) {
            if (g_dk.color_z_on) {
                col_as_z = dk_surf_find_color_by_va(&g_dk.surf, b->zeta_va);
                if (col_as_z && col_as_z != cs && col_as_z->drawn_seq > zs->cload_seq) {
                    color_to_depth_pass(col_as_z, zs);
                    zs->cload_seq = col_as_z->drawn_seq;
                    zs->drawn_seq = ++g_dk.surf.seq;
                    fresh_z = 0;
                }
            }
            if (fresh_z)
                clear_fresh_depth(zs);
            zv = &zs->depth_view;
        }
    }
    t1 = dk_prof_tick();
    if (g_dk.perf_on) g_dk.prof_surf += t1 - t0;

    /* 2. Textures (skip stages unused by shader_program: NONE/PASS_THROUGH/CLIP_PLANE!). */
    sh_prog = b->regs[0x1E70 / 4];
    for (i = 0; i < 4u; i++) {
        uint32_t tmode = (sh_prog >> (5u * i)) & 0x1Fu;
        uint32_t tbase, tva;
        int want_cube;
        tscale[i][0] = 1.0f;
        tscale[i][1] = 1.0f;

        if (tmode == 0u || tmode == 4u || tmode == 5u) {
            tex_h[i] = g_dk.white_handle;
            continue;
        }
        want_cube = (tmode == 3u);
        tbase = (0x1B00u + i * 0x40u) / 4u;
        tva = b->tex_va[i];

        if (!(b->regs[tbase + 3] & 0x40000000u) || !b->regs[tbase] || !tva) {
            tex_h[i] = want_cube ? g_dk.black_cube_handle : g_dk.white_handle;
            continue;
        }

        if (want_cube) {
            uint32_t fmt_reg = b->regs[tbase + 1];
            uint32_t samp_id = dk_tex_get_nv_sampler(g_dk.tex, b->regs[tbase + 2],
                                                     b->regs[tbase + 5], 0, 1.0f, 0.0f);
            if (!g_dk.cube_on || !(fmt_reg & 4u)) {
                tex_h[i] = dkMakeTextureHandle(dk_tex_black_cube_desc(g_dk.tex), samp_id);
                continue;
            }
            {
                uint32_t cw = 1u << ((fmt_reg >> 20) & 0xFu);
                uint32_t ch = 1u << ((fmt_reg >> 24) & 0xFu);
                uint32_t cfmt = (fmt_reg >> 8) & 0xFFu;
                uint32_t clvl = (fmt_reg >> 16) & 0xFu;
                uint32_t face = dk_tex_cube_face_bytes(cfmt, cw, ch, clvl);
                DkSurf *faces[6];
                int any = 0;
                uint32_t f;
                for (f = 0; f < 6u; f++) {
                    faces[f] = dk_surf_find_color_by_va(&g_dk.surf, tva + f * face);
                    if (faces[f]) any = 1;
                }
                if (any) {
                    uint32_t cdesc = cube_from_surfaces(tva, cw, ch, face, faces);
                    tex_h[i] = dkMakeTextureHandle(cdesc, samp_id);
                    continue;
                }
            }
            tex_h[i] = dk_tex_bind_stage(g_dk.tex, g_dk.cb, &g_dk.upload, b->regs, (int)i,
                                         tva, b->pal_va[i], g_dk.frame_id, 1,
                                         g_dk.mips_on, g_dk.aniso, g_dk.lod_bias, tscale[i]);
            continue;
        }

        /* 2D stage: check render targets first (O(1) bloom-filtered). */
        {
            DkSurf *rt_c = dk_surf_find_color_by_va(&g_dk.surf, tva);
            if (rt_c) {
                uint32_t tw = 0, th = 0;
                int is_lin = 0;
                uint32_t samp_id = dk_tex_get_nv_sampler(g_dk.tex, b->regs[tbase + 2],
                                                         b->regs[tbase + 5], 0, 1.0f, 0.0f);
                if (dk_tex_stage_info(b->regs, (int)i, &tw, &th, &is_lin)) {
                    if (is_lin) {
                        tscale[i][0] = 1.0f / (float)tw;
                        tscale[i][1] = 1.0f / (float)th;
                        rt_edge_fill(rt_c, tw, th);
                    }
                    dk_rt_scale(tw, th, rt_c->w, rt_c->h, rt_c->aa_sx, rt_c->aa_sy, tscale[i]);
                }
                if ((int32_t)(rt_c->drawn_seq - g_dk.img_sync_seq) > 0)
                    need_rt_barrier = 1;
                tex_h[i] = dkMakeTextureHandle(rt_c->desc_id, samp_id);
                continue;
            }
        }
        if (g_dk.ztex_on) {
            DkSurf *rt_d = dk_surf_find_depth_by_va(&g_dk.surf, tva);
            if (rt_d) {
                uint32_t tw = 0, th = 0, zdesc;
                uint32_t tfmt = (b->regs[tbase + 1] >> 8) & 0xFFu;
                int is_lin = 0, z_drawn = 0;
                uint32_t samp_id = dk_tex_get_nv_sampler(g_dk.tex, b->regs[tbase + 2],
                                                         b->regs[tbase + 5], 0, 1.0f, 0.0f);
                if (dk_tex_stage_info(b->regs, (int)i, &tw, &th, &is_lin)) {
                    if (is_lin) {
                        tscale[i][0] = 1.0f / (float)tw;
                        tscale[i][1] = 1.0f / (float)th;
                    }
                    dk_rt_scale(tw, th, rt_d->lw ? rt_d->lw : rt_d->w,
                                rt_d->lh ? rt_d->lh : rt_d->h,
                                rt_d->ax ? rt_d->ax : 1u, rt_d->ay ? rt_d->ay : 1u, tscale[i]);
                }
                zdesc = zconv_pass(rt_d, tfmt == 0x3Fu, &z_drawn);
                if (z_drawn)
                    need_rt_barrier = 1;
                tex_h[i] = dkMakeTextureHandle(zdesc, samp_id);
                continue;
            }
        }
        if (g_dk.movie_hd && g_mv.active && g_mv.va == tva) {
            uint32_t tfmt = (b->regs[tbase + 1] >> 8) & 0xFFu;
            if (tfmt == 0x12u || tfmt == 0x1Eu) {
                uint32_t odesc = 0, mw = 0, mh = 0;
                pthread_mutex_lock(&g_mv_lock);
                if (g_mv.active && g_mv.va == tva)
                    g_mv.tex_fmt = tfmt;
                pthread_mutex_unlock(&g_mv_lock);
                movie_gpu_update(tfmt);
                pthread_mutex_lock(&g_mv_lock);
                odesc = g_mv.out_desc;
                mw = g_mv.w;
                mh = g_mv.h;
                pthread_mutex_unlock(&g_mv_lock);
                if (odesc && mw && mh) {
                    tex_h[i] = dkMakeTextureHandle(odesc, dk_tex_default_sampler(g_dk.tex));
                    tscale[i][0] = 1.0f / (float)mw;
                    tscale[i][1] = 1.0f / (float)mh;
                    continue;
                }
            }
        }
        tex_h[i] = dk_tex_bind_stage(g_dk.tex, g_dk.cb, &g_dk.upload, b->regs, (int)i,
                                     tva, b->pal_va[i], g_dk.frame_id, 0,
                                     g_dk.mips_on, g_dk.aniso, g_dk.lod_bias, tscale[i]);
    }
    t2 = dk_prof_tick();
    if (g_dk.perf_on) g_dk.prof_tex += t2 - t1;

    /* 3. O(1) precompiled DKSH shader lookup (with fast consecutive-draw FS shortcut). */
    if (b->xform == 2 && b->vp_program) {
        if (b->vp_prog_gen != 0) {
            uint32_t slot = b->vp_prog_gen & (DK_VP_CACHE_SZ - 1u);
            if (g_dk.vp_cache[slot].gen == b->vp_prog_gen)
                vs = g_dk.vp_cache[slot].sh;
        }
        if (!vs) {
            uint64_t vs_key = dk_game_vs_vp_key(b->vp_program, b->vp_slots, b->vp_start);
            vs = dk_shader_get(g_dk.sh, vs_key, DK_STAGE_VERTEX);
            if (!vs) {
                DkProgRec rec;
                build_psh_key(b->regs, &pk);
                memset(&rec, 0, sizeof(rec));
                rec.magic = DK_PROG_REC_MAGIC;
                rec.xform = 2;
                rec.pk = pk;
                if (b->vp_slots <= 136u) {
                    rec.vp_start = b->vp_start;
                    rec.slots = b->vp_slots;
                    memcpy(rec.prog, b->vp_program, (size_t)b->vp_slots * 16u);
                }
                dk_shader_note_missing(g_dk.sh, vs_key, DK_STAGE_VERTEX, &rec, sizeof(rec));
                vs = dk_shader_fallback_vs(g_dk.sh);
            }
            if (vs && b->vp_prog_gen != 0) {
                uint32_t slot = b->vp_prog_gen & (DK_VP_CACHE_SZ - 1u);
                g_dk.vp_cache[slot].gen = b->vp_prog_gen;
                g_dk.vp_cache[slot].sh = vs;
            }
        }
    } else {
        vs = g_dk.vs_fixed_sh ? g_dk.vs_fixed_sh : dk_shader_fallback_vs(g_dk.sh);
    }

    {
        const uint32_t *r = b->regs;
        uint32_t ctl = r[0x1E60 / 4];
        /* 4-mode bit-identical FS selection:
         *   0 (fs_):    Early-Z, no discard, no sgn (covers ALWAYS, GEQUAL 0, and
         *               (GREATER|NOTEQUAL) 0 + SrcAlpha/{One,InvSrcAlpha} + !dw + !st_wr)
         *   1 (fsaez_): Early-Z + branchless alpha-test, no sgn (!dw && !st_wr)
         *   2 (fsa_):   Late-Z  + branchless alpha-test, no sgn (dw || st_wr)
         *   3 (fssgn_): Early-Z + branchless alpha-test + NV2A_SGN two-pass */
        int is_sgn = (g_dk.sgn_on && r[0x304 / 4] != 0 &&
                      (r[0x350 / 4] == 0xF005u || r[0x350 / 4] == 0xF006u) &&
                      r[0x344 / 4] == 1u && r[0x348 / 4] == 1u) ? 1 : 0;
        int dw = (zv != NULL && r[0x35C / 4] != 0) ? 1 : 0;
        int st_wr = 0;
        int fs_mode;
        if (zv != NULL && r[0x32C / 4] != 0 && (r[0x360 / 4] & 0xFFu) != 0) {
            uint32_t sf = r[0x370 / 4] ? r[0x370 / 4] : 0x1E00u;
            uint32_t sz = r[0x374 / 4] ? r[0x374 / 4] : 0x1E00u;
            uint32_t sp = r[0x378 / 4] ? r[0x378 / 4] : 0x1E00u;
            if (sf != 0x1E00u || sz != 0x1E00u || sp != 0x1E00u)
                st_wr = 1;
        }
        if (is_sgn) {
            fs_mode = 3;
        } else {
            uint32_t af = r[0x33C / 4];
            uint32_t aref = r[0x340 / 4] & 0xFFu;
            int at_needed = (r[0x300 / 4] != 0 && af != 0u && af != 0x207u);
            if (at_needed && af == 0x206u && aref == 0u) {
                /* GEQUAL 0 on clamped [0,1] alpha never discards. */
                at_needed = 0;
            } else if (at_needed && !dw && !st_wr && aref == 0u &&
                       (af == 0x204u || af == 0x205u) && r[0x304 / 4] != 0) {
                /* GREATER/NOTEQUAL 0 discards only a==0; with Add(SrcAlpha, One|InvSrcAlpha)
                 * and no depth/stencil writes, blending a==0 is an exact no-op (rain streaks!). */
                uint32_t bsrc = r[0x344 / 4], bdst = r[0x348 / 4], beq = r[0x350 / 4];
                if (bsrc == 0x0302u && (bdst == 0x0303u || bdst == 0x0001u) &&
                    (beq == 0x8006u || beq == 0u))
                    at_needed = 0;
            }
            if (!at_needed)
                fs_mode = 0;
            else if (!dw && !st_wr)
                fs_mode = 1;
            else
                fs_mode = 2;
        }
        uint32_t sh_canon = sh_prog & 0xFFFFFu;
        uint32_t omask = ((((sh_canon >> 10) & 0x1Fu) == 15u || ((sh_canon >> 10) & 0x1Fu) == 16u) ? 0x000F0000u : 0u)
                       | ((((sh_canon >> 15) & 0x1Fu) == 15u || ((sh_canon >> 15) & 0x1Fu) == 16u) ? 0x00F00000u : 0u);
        int same_fs = g_dk.last_fs_valid &&
                      g_dk.last_fs_mode == fs_mode &&
                      g_dk.last_fs_pk.control == ctl &&
                      g_dk.last_fs_pk.final0 == r[0x288 / 4] &&
                      g_dk.last_fs_pk.final1 == r[0x28C / 4] &&
                      g_dk.last_fs_pk.shader_program == sh_canon &&
                      g_dk.last_fs_pk.other_input == (r[0x1E78 / 4] & omask);
        if (same_fs) {
            uint32_t s, nst = ctl & 0xFFu;
            if (nst > 8u) nst = 8u;
            for (s = 0; s < nst; s++) {
                if (g_dk.last_fs_pk.color_icw[s] != r[0xAC0 / 4 + s] ||
                    g_dk.last_fs_pk.color_ocw[s] != r[0x1E40 / 4 + s] ||
                    g_dk.last_fs_pk.alpha_icw[s] != r[0x260 / 4 + s] ||
                    g_dk.last_fs_pk.alpha_ocw[s] != r[0xAA0 / 4 + s]) {
                    same_fs = 0;
                    break;
                }
            }
        }
        if (same_fs) {
            pk.control = ctl;
            fs = g_dk.last_fs_sh;
        } else {
            uint32_t fslot;
            build_psh_key(r, &pk);
            fslot = (fast_psh_hash(&pk) ^ ((uint32_t)fs_mode * 0x9E3779B9u)) & (DK_FS_CACHE_SZ - 1u);
            if (g_dk.fs_cache[fslot].valid && g_dk.fs_cache[fslot].mode == (uint8_t)fs_mode &&
                memcmp(&g_dk.fs_cache[fslot].pk, &pk, sizeof(pk)) == 0) {
                fs = g_dk.fs_cache[fslot].sh;
            } else {
                uint64_t fs_key;
                if (fs_mode == 0)      fs_key = dk_game_fs_key(&pk, sizeof(pk));
                else if (fs_mode == 1) fs_key = dk_game_fs_atez_key(&pk, sizeof(pk));
                else if (fs_mode == 2) fs_key = dk_game_fs_atest_key(&pk, sizeof(pk));
                else                   fs_key = dk_game_fs_sgn_key(&pk, sizeof(pk));
                fs = dk_shader_get(g_dk.sh, fs_key, DK_STAGE_FRAGMENT);
                if (!fs && (fs_mode == 1 || fs_mode == 3))
                    fs = dk_shader_get(g_dk.sh, dk_game_fs_atest_key(&pk, sizeof(pk)), DK_STAGE_FRAGMENT);
                if (!fs && fs_mode != 0)
                    fs = dk_shader_get(g_dk.sh, dk_game_fs_key(&pk, sizeof(pk)), DK_STAGE_FRAGMENT);
                if (!fs) {
                    DkProgRec rec;
                    memset(&rec, 0, sizeof(rec));
                    rec.magic = DK_PROG_REC_MAGIC;
                    rec.xform = b->xform == 2 ? 2 : 1;
                    rec.pk = pk;
                    if (rec.xform == 2 && b->vp_program && b->vp_slots <= 136u) {
                        rec.vp_start = b->vp_start;
                        rec.slots = b->vp_slots;
                        memcpy(rec.prog, b->vp_program, (size_t)b->vp_slots * 16u);
                    }
                    dk_shader_note_missing(g_dk.sh, fs_key, DK_STAGE_FRAGMENT, &rec, sizeof(rec));
                    fs = dk_shader_fallback_fs(g_dk.sh);
                }
                if (fs) {
                    g_dk.fs_cache[fslot].valid = 1;
                    g_dk.fs_cache[fslot].mode = (uint8_t)fs_mode;
                    g_dk.fs_cache[fslot].pk = pk;
                    g_dk.fs_cache[fslot].sh = fs;
                }
            }
            if (fs) {
                g_dk.last_fs_valid = 1;
                g_dk.last_fs_mode = fs_mode;
                g_dk.last_fs_pk = pk;
                g_dk.last_fs_sh = fs;
            }
        }
        if (fs_mode == 2)
            g_dk.stat_at_draws++;
        else
            g_dk.stat_ez_draws++;
    }
    if (!vs || !fs)
        return;
    /* Fallback FS declares sampler2D t0: never feed it a Cubemap descriptor. */
    if (fs == dk_shader_fallback_fs(g_dk.sh) && (sh_prog & 0x1Fu) == 3u)
        tex_h[0] = g_dk.white_handle;
    t3 = dk_prof_tick();
    if (g_dk.perf_on) g_dk.prof_sh += t3 - t2;

    /* 4. Vertex streaming: pre-baked constant template + __builtin_ctz active-bit loop
     *    (typically 2-4 iterations instead of 16) + O(1) vtx_epoch cache. */
    {
        uint16_t active_mask = (uint16_t)(b->attr_direct | b->attr_present);
        uint16_t absent_mask = (uint16_t)(~active_mask);
        uint32_t const_buf_id = UINT32_MAX;
        uint32_t m;

        if (absent_mask != 0) {
            if (b->attr_const_gen == 0 || g_dk.aconst_last_gen != b->attr_const_gen ||
                !g_dk.aconst_last_gpu) {
                DkGpuAddr gpu = 0;
                void *dst = dk_upload_alloc(&g_dk.upload, 256u, 16u, &gpu);
                if (!dst) {
                    g_dk.stat_up_drops++;
                    return;
                }
                memcpy(dst, b->attr_const, 256u);
                g_dk.aconst_last_gen = b->attr_const_gen;
                g_dk.aconst_last_gpu = gpu;
            }
            const_buf_id = 0u;
            num_bufs = 1u;
            bufs[0].stride = 0u;
            bufs[0].divisor = 0u;
            buf_ext[0].addr = g_dk.aconst_last_gpu;
            buf_ext[0].size = 256u;
            buf_base[0] = NULL;
            memcpy(attribs, g_dk.const_attribs, sizeof(attribs));
        } else {
            memset(attribs, 0, sizeof(attribs));
        }

        for (m = active_mask; m != 0; m &= m - 1u) {
            uint16_t bit;
            a = (uint32_t)__builtin_ctz(m);
            bit = (uint16_t)(1u << a);
            if ((b->attr_direct & bit) && b->direct[a].ptr != NULL) {
                DkVtxAttribSize dsz;
                DkVtxAttribType dt;
                int bgra = 0;
                uint32_t ab = 0;
                if (dk_conv_vtx_attrib(b->direct[a].type, b->direct[a].size, &dsz, &dt, &bgra, &ab)) {
                    uint32_t stride = b->direct[a].stride ? b->direct[a].stride : ab;
                    const uint8_t *ptr = b->direct[a].ptr;
                    uint32_t bytes = stride * b->vertex_count;
                    DkGpuAddr gpu = 0;
                    int found = 0;

                    for (i = (const_buf_id == 0u ? 1u : 0u); i < num_bufs; i++) {
                        if (buf_base[i] && bufs[i].stride == stride && buf_ext[i].size >= bytes) {
                            ptrdiff_t delta = ptr - buf_base[i];
                            if (delta >= 0 && (uint32_t)delta + ab <= stride) {
                                attribs[a].bufferId = i;
                                attribs[a].offset = (uint32_t)delta;
                                attribs[a].size = dsz;
                                attribs[a].type = dt;
                                attribs[a].isBgra = (uint32_t)bgra;
                                found = 1;
                                break;
                            }
                        }
                    }
                    if (found)
                        continue;

                    if (b->vtx_epoch != 0) {
                        uint32_t k = (uint32_t)(((uintptr_t)ptr >> 4) ^ ((uintptr_t)ptr >> 14)) & (DK_VCACHE_SZ - 1u);
                        if (g_dk.vcache[k].tag == g_dk.vcache_tag &&
                            g_dk.vcache[k].epoch == b->vtx_epoch &&
                            g_dk.vcache[k].ptr == ptr &&
                            g_dk.vcache[k].stride == stride &&
                            g_dk.vcache[k].bytes >= bytes) {
                            if (g_dk.svbo_audit) {
                                const uint8_t *ccpu = NULL;
                                if (g_dk.vcache[k].gpu >= g_dk.upload.gpu &&
                                    g_dk.vcache[k].gpu + bytes <= g_dk.upload.gpu + g_dk.upload.size)
                                    ccpu = g_dk.upload.cpu + (g_dk.vcache[k].gpu - g_dk.upload.gpu);
                                else if (g_dk.vcache[k].gpu >= g_dk.svbo_gpu &&
                                         g_dk.vcache[k].gpu + bytes <= g_dk.svbo_gpu + DK_SVBO_MEM_SZ)
                                    ccpu = g_dk.svbo_cpu + (g_dk.vcache[k].gpu - g_dk.svbo_gpu);
                                if (ccpu && memcmp(ccpu, ptr, bytes) != 0) {
                                    g_dk.stat_vcache_stale++;
                                    if (g_dk.stat_vcache_stale <= 20u)
                                        fprintf(stderr, "  [VCACHE-STALE] f=%u bytes=%u st=%u ep=%u xf=%u tex0=0x%08X\n",
                                                g_dk.frame_id, bytes, stride, b->vtx_epoch, b->xform, b->tex_va[0]);
                                }
                            }
                            gpu = g_dk.vcache[k].gpu;
                            bytes = g_dk.vcache[k].bytes;
                            found = 1;
                        }
                    }

                    if (!found && !b->is_inline &&
                        svbo_lookup_or_upload(ptr, bytes, stride, b->vtx_epoch, b->xform, b->tex_va[0], &gpu)) {
                        found = 1;
                        if (b->vtx_epoch != 0) {
                            uint32_t k = (uint32_t)(((uintptr_t)ptr >> 4) ^ ((uintptr_t)ptr >> 14)) & (DK_VCACHE_SZ - 1u);
                            g_dk.vcache[k].tag = g_dk.vcache_tag;
                            g_dk.vcache[k].epoch = b->vtx_epoch;
                            g_dk.vcache[k].ptr = ptr;
                            g_dk.vcache[k].stride = stride;
                            g_dk.vcache[k].bytes = bytes;
                            g_dk.vcache[k].gpu = gpu;
                        }
                    }

                    if (!found) {
                        void *dst = dk_upload_alloc(&g_dk.upload, bytes, 16u, &gpu);
                        if (!dst) {
                            g_dk.stat_up_drops++;
                            if (g_dk.stat_up_drops <= 5u)
                                fprintf(stderr, "  [DK] upload ring full (%u/%u KiB) on draw v=%u stride=%u\n",
                                        g_dk.upload.off >> 10, g_dk.upload.slot_size >> 10, b->vertex_count, stride);
                            return;
                        }
                        memcpy(dst, ptr, bytes);
                        if (b->vtx_epoch != 0) {
                            uint32_t k = (uint32_t)(((uintptr_t)ptr >> 4) ^ ((uintptr_t)ptr >> 14)) & (DK_VCACHE_SZ - 1u);
                            g_dk.vcache[k].tag = g_dk.vcache_tag;
                            g_dk.vcache[k].epoch = b->vtx_epoch;
                            g_dk.vcache[k].ptr = ptr;
                            g_dk.vcache[k].stride = stride;
                            g_dk.vcache[k].bytes = bytes;
                            g_dk.vcache[k].gpu = gpu;
                        }
                    }
                    attribs[a].bufferId = num_bufs;
                    attribs[a].offset = 0u;
                    attribs[a].size = dsz;
                    attribs[a].type = dt;
                    attribs[a].isBgra = (uint32_t)bgra;
                    bufs[num_bufs].stride = stride;
                    bufs[num_bufs].divisor = 0u;
                    buf_ext[num_bufs].addr = gpu;
                    buf_ext[num_bufs].size = bytes;
                    buf_base[num_bufs] = ptr;
                    num_bufs++;
                    continue;
                }
            }
            if ((b->attr_present & bit) && b->attrs) {
                uint32_t bytes = b->vertex_count * 16u;
                DkGpuAddr gpu = 0;
                float *dst = (float *)dk_upload_alloc(&g_dk.upload, bytes, 16u, &gpu);
                if (!dst) {
                    g_dk.stat_up_drops++;
                    return;
                }
                for (i = 0; i < b->vertex_count; i++)
                    memcpy(dst + i * 4u, b->attrs + (i * NV2A_RAW_ATTRS + a) * 4u, 16u);
                attribs[a].bufferId = num_bufs;
                attribs[a].offset = 0u;
                attribs[a].size = DkVtxAttribSize_4x32;
                attribs[a].type = DkVtxAttribType_Float;
                bufs[num_bufs].stride = 16u;
                bufs[num_bufs].divisor = 0u;
                buf_ext[num_bufs].addr = gpu;
                buf_ext[num_bufs].size = bytes;
                buf_base[num_bufs] = NULL;
                num_bufs++;
            } else if (const_buf_id == UINT32_MAX) {
                DkGpuAddr gpu = 0;
                void *dst = dk_upload_alloc(&g_dk.upload, 256u, 16u, &gpu);
                if (!dst) { g_dk.stat_up_drops++; return; }
                memcpy(dst, b->attr_const, 256u);
                const_buf_id = num_bufs++;
                bufs[const_buf_id].stride = 0u;
                bufs[const_buf_id].divisor = 0u;
                buf_ext[const_buf_id].addr = gpu;
                buf_ext[const_buf_id].size = 256u;
                buf_base[const_buf_id] = NULL;
                attribs[a].bufferId = const_buf_id;
                attribs[a].offset = a * 16u;
                attribs[a].size = DkVtxAttribSize_4x32;
                attribs[a].type = DkVtxAttribType_Float;
            }
        }
    }

    if (b->index_count && b->indices) {
        uint32_t ibytes = b->index_count * 4u;
        void *idst = dk_upload_alloc(&g_dk.upload, ibytes, 16u, &idx_gpu);
        if (!idst) {
            g_dk.stat_up_drops++;
            return;
        }
        memcpy(idst, b->indices, ibytes);
    }
    t4 = dk_prof_tick();
    if (g_dk.perf_on) g_dk.prof_vtx += t4 - t3;

    /* Ensure copy-engine uploads, descriptors, new shader code and RT-as-tex writes are visible. */
    sync_gpu_caches(0, need_rt_barrier);

    /* 5. Fast raw-register state skip + Deko3D state shadow binding. */
    cv = &cs->color_view;
    {
        const uint32_t *r = b->regs;
        uint32_t sregs[22] = {
            r[0x200 / 4], r[0x204 / 4],
            r[0x304 / 4], r[0x344 / 4], r[0x348 / 4], r[0x350 / 4], r[0x34C / 4],
            r[0x30C / 4], r[0x354 / 4], r[0x35C / 4], r[0x358 / 4],
            r[0x308 / 4], r[0x39C / 4], r[0x3A0 / 4],
            r[0x32C / 4], r[0x364 / 4], r[0x368 / 4], r[0x36C / 4],
            r[0x370 / 4], r[0x374 / 4], r[0x378 / 4], r[0x360 / 4]
        };
        if (g_dk.st.valid && g_dk.st.regs_valid &&
            g_dk.st.cs == cs && g_dk.st.zs == zs &&
            memcmp(g_dk.st.state_regs, sregs, sizeof(sregs)) == 0) {
            sgn_eq = g_dk.st.sgn_eq;
            bl = g_dk.st.bl;
        } else {
            vp.x = 0.0f; vp.y = 0.0f; vp.width = (float)cs->pw; vp.height = (float)cs->ph;
            vp.near = 0.0f; vp.far = 1.0f;
            dk_surface_scissor(r, cs, &sc);
            if (zs && zv) {
                if (sc.x >= zs->alloc_pw) sc.x = 0;
                if (sc.y >= zs->alloc_ph) sc.y = 0;
                if (sc.x + sc.width > zs->alloc_pw) sc.width = zs->alloc_pw - sc.x;
                if (sc.y + sc.height > zs->alloc_ph) sc.height = zs->alloc_ph - sc.y;
            }
            dk_state_from_regs(r, zv != NULL, &rast, &ds, &col, &cw, &bl,
                               &sref, &smask, &swmask, bconst, &sgn_eq);

            if (!g_dk.st.valid || g_dk.st.cv != cv || g_dk.st.zv != zv) {
                dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, zv);
                g_dk.st.cv = cv;
                g_dk.st.zv = zv;
            }
            if (!g_dk.st.valid || memcmp(&g_dk.st.vp, &vp, sizeof(vp)) != 0) {
                dkCmdBufSetViewports(g_dk.cb, 0, &vp, 1);
                g_dk.st.vp = vp;
            }
            if (!g_dk.st.valid || memcmp(&g_dk.st.sc, &sc, sizeof(sc)) != 0) {
                dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
                g_dk.st.sc = sc;
            }
            if (!g_dk.st.valid || memcmp(&g_dk.st.rast, &rast, sizeof(rast)) != 0) {
                dkCmdBufBindRasterizerState(g_dk.cb, &rast);
                g_dk.st.rast = rast;
            }
            if (!g_dk.st.valid || memcmp(&g_dk.st.ds, &ds, sizeof(ds)) != 0) {
                dkCmdBufBindDepthStencilState(g_dk.cb, &ds);
                g_dk.st.ds = ds;
            }
            if (!g_dk.st.valid || memcmp(&g_dk.st.col, &col, sizeof(col)) != 0) {
                dkCmdBufBindColorState(g_dk.cb, &col);
                g_dk.st.col = col;
            }
            if (!g_dk.st.valid || memcmp(&g_dk.st.cw, &cw, sizeof(cw)) != 0) {
                dkCmdBufBindColorWriteState(g_dk.cb, &cw);
                g_dk.st.cw = cw;
            }
            if (!g_dk.st.valid || memcmp(&g_dk.st.bl, &bl, sizeof(bl)) != 0) {
                dkCmdBufBindBlendState(g_dk.cb, 0, &bl);
                g_dk.st.bl = bl;
            }
            if (!g_dk.st.valid || memcmp(g_dk.st.bconst, bconst, sizeof(bconst)) != 0) {
                dkCmdBufSetBlendConst(g_dk.cb, bconst[0], bconst[1], bconst[2], bconst[3]);
                memcpy(g_dk.st.bconst, bconst, sizeof(bconst));
            }
            if (!g_dk.st.valid || g_dk.st.sref != sref || g_dk.st.smask != smask || g_dk.st.swmask != swmask) {
                dkCmdBufSetStencil(g_dk.cb, DkFace_FrontAndBack, swmask, sref, smask);
                g_dk.st.sref = sref;
                g_dk.st.smask = smask;
                g_dk.st.swmask = swmask;
            }
            memcpy(g_dk.st.state_regs, sregs, sizeof(sregs));
            g_dk.st.cs = cs;
            g_dk.st.zs = zs;
            g_dk.st.sgn_eq = sgn_eq;
            g_dk.st.regs_valid = 1;
        }
    }
    if (!g_dk.st.valid || g_dk.st.vs != vs || g_dk.st.fs != fs) {
        const DkShader *shaders[2] = { vs, fs };
        dkCmdBufBindShaders(g_dk.cb, DkStageFlag_Vertex | DkStageFlag_Fragment, shaders, 2);
        g_dk.st.vs = vs;
        g_dk.st.fs = fs;
    }
    if (!g_dk.st.valid || memcmp(g_dk.st.tex_h, tex_h, sizeof(tex_h)) != 0) {
        dkCmdBufBindTextures(g_dk.cb, DkStage_Fragment, 0, tex_h, 4);
        memcpy(g_dk.st.tex_h, tex_h, sizeof(tex_h));
    }
    if (!g_dk.st.valid || memcmp(g_dk.st.attribs, attribs, sizeof(attribs)) != 0) {
        dkCmdBufBindVtxAttribState(g_dk.cb, attribs, NV2A_RAW_ATTRS);
        memcpy(g_dk.st.attribs, attribs, sizeof(attribs));
    }
    if (!g_dk.st.valid || g_dk.st.num_bufs != num_bufs ||
        memcmp(g_dk.st.bufs, bufs, num_bufs * sizeof(DkVtxBufferState)) != 0) {
        dkCmdBufBindVtxBufferState(g_dk.cb, bufs, num_bufs);
        memcpy(g_dk.st.bufs, bufs, num_bufs * sizeof(DkVtxBufferState));
    }
    if (!g_dk.st.valid || g_dk.st.num_bufs != num_bufs ||
        memcmp(g_dk.st.buf_ext, buf_ext, num_bufs * sizeof(DkBufExtents)) != 0) {
        dkCmdBufBindVtxBuffers(g_dk.cb, 0, buf_ext, num_bufs);
        memcpy(g_dk.st.buf_ext, buf_ext, num_bufs * sizeof(DkBufExtents));
    }
    g_dk.st.num_bufs = num_bufs;
    t5 = dk_prof_tick();
    if (g_dk.perf_on) g_dk.prof_st += t5 - t4;

    /* 6. Streaming UBOs with dedup (zero push_ubo WFI stalls!). */
    fill_vs_ubo(b, cs, &vsu);
    if (!g_dk.st.last_vsu_valid || memcmp(&g_dk.st.last_vsu, &vsu, sizeof(vsu)) != 0) {
        g_dk.st.last_vsu_gpu = upload_ubo(&vsu, sizeof(vsu), g_dk.ubo_vs_gpu);
        g_dk.st.last_vsu = vsu;
        g_dk.st.last_vsu_valid = 1;
    }
    if (!g_dk.st.valid || g_dk.st.ubo_vs_gpu != g_dk.st.last_vsu_gpu) {
        dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Vertex, DK_UBO_VS_FRAME,
                                  g_dk.st.last_vsu_gpu, sizeof(vsu));
        g_dk.st.ubo_vs_gpu = g_dk.st.last_vsu_gpu;
    }

    if (b->xform == 2 && b->vp_consts && b->vp_const_count > 0) {
        DkGpuAddr vsc_gpu = 0;
        uint32_t cslot = b->vp_const_gen & (DK_VSC_CACHE_SZ - 1u);
        if (b->vp_const_gen != 0 &&
            g_dk.vsc_cache[cslot].tag == g_dk.vcache_tag &&
            g_dk.vsc_cache[cslot].gen == b->vp_const_gen &&
            g_dk.vsc_cache[cslot].gpu != 0) {
            vsc_gpu = g_dk.vsc_cache[cslot].gpu;
            g_dk.stat_vsc_hits++;
        } else {
            uint32_t nc = b->vp_const_count > 192u ? 192u : b->vp_const_count;
            size_t cbytes = (size_t)nc * 16u;
            DkGpuAddr gpu = 0;
            void *dst = dk_upload_alloc(&g_dk.upload, sizeof(DkVsConsts), DK_UNIFORM_BUF_ALIGNMENT, &gpu);
            if (dst) {
                memcpy(dst, b->vp_consts, cbytes);
                if (cbytes < sizeof(DkVsConsts))
                    memset((uint8_t *)dst + cbytes, 0, sizeof(DkVsConsts) - cbytes);
                vsc_gpu = gpu;
            } else {
                DkVsConsts vsc;
                memcpy(vsc.c, b->vp_consts, cbytes);
                if (cbytes < sizeof(DkVsConsts))
                    memset((uint8_t *)vsc.c + cbytes, 0, sizeof(DkVsConsts) - cbytes);
                push_ubo(g_dk.cb, g_dk.ubo_vsc_gpu, sizeof(vsc), &vsc);
                vsc_gpu = g_dk.ubo_vsc_gpu;
            }
            if (b->vp_const_gen != 0 && vsc_gpu != g_dk.ubo_vsc_gpu) {
                g_dk.vsc_cache[cslot].tag = g_dk.vcache_tag;
                g_dk.vsc_cache[cslot].gen = b->vp_const_gen;
                g_dk.vsc_cache[cslot].gpu = vsc_gpu;
            }
            g_dk.stat_vsc_miss++;
        }
        if (!g_dk.st.valid || g_dk.st.ubo_vsc_gpu != vsc_gpu) {
            dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Vertex, DK_UBO_VS_CONSTS,
                                      vsc_gpu, sizeof(DkVsConsts));
            g_dk.st.ubo_vsc_gpu = vsc_gpu;
        }
    }
    t6 = dk_prof_tick();
    if (g_dk.perf_on) g_dk.prof_ubo += t6 - t5;

    /* 7. FS UBO & draw dispatch (including signed-blend two-pass). */
    if (sgn_eq && g_dk.sgn_on) {
        g_dk.st.valid = 1;
        g_dk.st.regs_valid = 0; /* blend state modified per pass */
        int pass;
        for (pass = 1; pass <= 2; pass++) {
            DkBlendOp op = ((sgn_eq == 0xF005u) == (pass == 1)) ? DkBlendOp_Add : DkBlendOp_RevSub;
            DkGpuAddr fgpu;
            dkBlendStateSetOps(&bl, op, op);
            dkBlendStateSetFactors(&bl, DkBlendFactor_One, DkBlendFactor_One,
                                   DkBlendFactor_One, DkBlendFactor_One);
            dkCmdBufBindBlendState(g_dk.cb, 0, &bl);
            g_dk.st.bl = bl;
            fill_fs_ubo(b->regs, &pk, tscale, pass, &fsu);
            fgpu = upload_ubo(&fsu, sizeof(fsu), g_dk.ubo_fs_gpu);
            dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Fragment, DK_UBO_FS_FRAME, fgpu, sizeof(fsu));
            g_dk.st.ubo_fs_gpu = fgpu;
            g_dk.st.last_fsu_valid = 0;
            if (b->index_count && idx_gpu) {
                dkCmdBufBindIdxBuffer(g_dk.cb, DkIdxFormat_Uint32, idx_gpu);
                dkCmdBufDrawIndexed(g_dk.cb, dk_conv_prim(b->prim), b->index_count, 1, 0, 0, 0);
            } else {
                dkCmdBufDraw(g_dk.cb, dk_conv_prim(b->prim), b->vertex_count, 1, 0, 0);
            }
        }
        g_dk.stat_sgn_draws++;
    } else {
        fill_fs_ubo(b->regs, &pk, tscale, 0, &fsu);
        if (!g_dk.st.last_fsu_valid || memcmp(&g_dk.st.last_fsu, &fsu, sizeof(fsu)) != 0) {
            g_dk.st.last_fsu_gpu = upload_ubo(&fsu, sizeof(fsu), g_dk.ubo_fs_gpu);
            g_dk.st.last_fsu = fsu;
            g_dk.st.last_fsu_valid = 1;
        }
        if (!g_dk.st.valid || g_dk.st.ubo_fs_gpu != g_dk.st.last_fsu_gpu) {
            dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Fragment, DK_UBO_FS_FRAME,
                                      g_dk.st.last_fsu_gpu, sizeof(fsu));
            g_dk.st.ubo_fs_gpu = g_dk.st.last_fsu_gpu;
        }
        g_dk.st.valid = 1;
        if (b->index_count && idx_gpu) {
            dkCmdBufBindIdxBuffer(g_dk.cb, DkIdxFormat_Uint32, idx_gpu);
            dkCmdBufDrawIndexed(g_dk.cb, dk_conv_prim(b->prim), b->index_count, 1, 0, 0, 0);
        } else {
            dkCmdBufDraw(g_dk.cb, dk_conv_prim(b->prim), b->vertex_count, 1, 0, 0);
        }
    }

    if (g_dk.upload.off > g_dk.stat_up_peak)
        g_dk.stat_up_peak = g_dk.upload.off;
    cs->drawn_seq = ++g_dk.surf.seq;
    if (zs && zv && g_dk.st.ds.depthWriteEnable)
        zs->drawn_seq = cs->drawn_seq;
    g_dk.pending_render = 1;
    if (cs->w >= 640u && cs->h >= 400u)
        g_dk.last_surf = cs;
    g_dk.stat_draws++;
    g_dk.sub_draws++;
    if (g_dk.perf_on) {
        t7 = armGetSystemTick();
        g_dk.prof_draw += t7 - t6;
    }
}

static void dk_blit(const Nv2aBlit *b)
{
    DkSurf *src, *dst;
    uint32_t sw, sh, dw, dh;
    DkImageRect sr, dr;

    if (!b || !b->w || !b->h || !dk_init())
        return;
    src = dk_surf_find_color_by_va(&g_dk.surf, b->src_va);
    dst = dk_surf_find_color_by_va(&g_dk.surf, b->dst_va);
    if (!src || !dst || src == dst)
        return;
    sw = b->sx < src->w ? src->w - b->sx : 0;
    sh = b->sy < src->h ? src->h - b->sy : 0;
    dw = b->dx < dst->w ? dst->w - b->dx : 0;
    dh = b->dy < dst->h ? dst->h - b->dy : 0;
    if (sw > b->w) sw = b->w;
    if (sh > b->h) sh = b->h;
    if (dw > sw) dw = sw;
    if (dh > sh) dh = sh;
    if (!dw || !dh)
        return;

    cmdbuf_begin_frame();
    sr.x = to_stored(b->sx, src->pw, src->w);
    sr.y = to_stored(b->sy, src->ph, src->h);
    sr.z = 0;
    sr.width = to_stored(b->sx + dw, src->pw, src->w) - sr.x;
    sr.height = to_stored(b->sy + dh, src->ph, src->h) - sr.y;
    sr.depth = 1;
    dr.x = to_stored(b->dx, dst->pw, dst->w);
    dr.y = to_stored(b->dy, dst->ph, dst->h);
    dr.z = 0;
    dr.width = to_stored(b->dx + dw, dst->pw, dst->w) - dr.x;
    dr.height = to_stored(b->dy + dh, dst->ph, dst->h) - dr.y;
    dr.depth = 1;
    if (!sr.width || !sr.height || !dr.width || !dr.height)
        return;

    if (g_dk.pending_render || g_dk.pending_transfer)
        emit_barrier(DkBarrier_Full, DkInvalidateFlags_Image);
    dkCmdBufBlitImage(g_dk.cb, &src->color_view, &sr, &dst->color_view, &dr,
                      DkBlitFlag_FilterNearest, 0);
    g_dk.pending_transfer = 1;
    dst->drawn_seq = ++g_dk.surf.seq;
    if (dst->vw_frame != g_dk.frame_id || dst->vw < src->vw)
        dst->vw = src->vw;
    dst->vw_frame = g_dk.frame_id;
    invalidate_gpu_state();
    g_dk.stat_blits++;
}

static uint32_t present_width(const DkSurf *s)
{
    uint32_t vw = s->vw ? s->vw : s->w;
    if (vw > s->w) vw = s->w;
    if (g_dk.edge_trim && vw > 640u + (uint32_t)g_dk.edge_trim)
        vw -= (uint32_t)g_dk.edge_trim;
    return vw;
}

static void dk_flip(void)
{
    uint64_t t0;
    int img_slot = 0;
    DkFence acq_fence;
    const DkImageView *fbv;
    const DkShader *fxaa_fs, *ph_fs;
    DkScissor sc;

    if (!dk_init())
        return;
    t0 = dk_prof_tick();
    cmdbuf_begin_frame();

    if (g_dk.movie_hd)
        movie_gpu_update(g_mv.tex_fmt ? g_mv.tex_fmt : 0x1Eu);

    dkSwapchainAcquireImage(g_dk.swapchain, &img_slot, &acq_fence);
    if (img_slot < 0 || (uint32_t)img_slot >= DK_FRAMES)
        return;
    if (dk_check_queue("acquire fence"))
        dkQueueWaitFence(g_dk.queue, &acq_fence);
    fbv = &g_dk.fb_views[img_slot];

    sync_gpu_caches(g_dk.pending_transfer, g_dk.pending_render);

    if (g_dk.last_surf) {
        DkSurf *s = g_dk.last_surf;
        uint32_t vw = present_width(s);
        uint32_t sw = to_stored(vw, s->pw, s->w);
        int rect[4];
        DkFixedUniforms u;
        DkResHandle hs[2];
        int held43 = 0, do_fill = 0;
        float full[4], crop[4], band[2];

        nv2a_present_rect((float)vw, (float)s->h, (int)g_dk.fb_w, (int)g_dk.fb_h, rect);
        if (rect[0] < 0) rect[0] = 0;
        if (rect[1] < 0) rect[1] = 0;
        if (rect[2] < 1) rect[2] = (int)g_dk.fb_w;
        if (rect[3] < 1) rect[3] = (int)g_dk.fb_h;
        if ((uint32_t)rect[0] + (uint32_t)rect[2] > g_dk.fb_w) rect[2] = (int)(g_dk.fb_w - (uint32_t)rect[0]);
        if ((uint32_t)rect[1] + (uint32_t)rect[3] > g_dk.fb_h) rect[3] = (int)(g_dk.fb_h - (uint32_t)rect[1]);

        /* Held 4:3 (boot movies): center 640 columns in a 4:3 box (matching nv2a_gl.c). */
        if (g_dk.fill_hold > 0 && xbox_video_widescreen() && s->aa_sx <= 1u &&
            vw > 640u && s->h >= 400u) {
            int nw = rect[3] * 4 / 3;
            if (nw < rect[2]) {
                rect[0] += (rect[2] - nw) / 2;
                rect[2] = nw;
            }
            held43 = 1;
        }

        full[0] = 0.0f;
        full[1] = (float)vw / (float)s->w;
        full[2] = 0.0f;
        full[3] = 1.0f;
        if (held43) {
            float bw = (float)(vw - 640u) * 0.5f;
            full[0] = bw / (float)s->w;
            full[1] = ((float)vw - bw) / (float)s->w;
        }
        crop[0] = full[0]; crop[1] = full[1]; crop[2] = full[2]; crop[3] = full[3];
        band[0] = 0.025f; band[1] = 0.975f;

        if (g_dk.fill_on && g_dk.fill_hold <= 0 && s->aa_sx <= 1u &&
            vw > 640u && s->h >= 400u) {
            float bandw = (float)(vw - 640u) * 0.5f;
            float pa = (16.0f / 9.0f) / ((float)vw / (float)s->h);
            float keep = 640.0f * pa * 9.0f / 16.0f;
            float cy = ((float)s->h - keep) * 0.5f;
            if (cy < 0.0f) cy = 0.0f;
            crop[0] = bandw / (float)s->w;
            crop[1] = ((float)vw - bandw) / (float)s->w;
            crop[2] = cy / (float)s->h;
            crop[3] = 1.0f - cy / (float)s->h;
            band[0] = bandw * 0.5f / (float)s->w;
            band[1] = ((float)vw - bandw * 0.5f) / (float)s->w;
            do_fill = 1;
        }

        /* Run 1x1 fill_steady BEFORE binding swapchain fbv (avoids fbv->steady->fbv switch). */
        if (do_fill && g_dk.steady_on && !g_dk.fill_freeze) {
            const DkShader *fs_st = dk_shader_fixed(g_dk.sh, DK_SH_FS_FILL_STEADY, DK_STAGE_FRAGMENT);
            if (fs_st) {
                int nxt = 1 - g_dk.steady_cur;
                const DkImageView *stv = &g_dk.steady_view[nxt];
                DkFixedUniforms su;
                DkResHandle shs[2];
                memset(&su, 0, sizeof(su));
                memcpy(su.p0, full, 16);
                su.p1[0] = band[0];
                su.p1[1] = band[1];
                su.p1[2] = 2.0f * band[0];
                shs[0] = dkMakeTextureHandle(s->desc_id, dk_tex_default_sampler(g_dk.tex));
                shs[1] = dkMakeTextureHandle(g_dk.steady_desc[g_dk.steady_cur], dk_tex_default_sampler(g_dk.tex));
                dkCmdBufBindRenderTargets(g_dk.cb, &stv, 1, NULL);
                draw_fullscreen_pass(fs_st, 1, 1, &su, shs, 2);
                emit_barrier(DkBarrier_Full, DkInvalidateFlags_Image);
                g_dk.steady_cur = nxt;
            }
        }

        /* Bind swapchain fbv once; skip 8 MiB clear when present covers full screen. */
        dkCmdBufBindRenderTargets(g_dk.cb, &fbv, 1, NULL);
        if (rect[0] > 0 || rect[1] > 0 || (uint32_t)rect[2] < g_dk.fb_w || (uint32_t)rect[3] < g_dk.fb_h) {
            sc.x = 0; sc.y = 0; sc.width = g_dk.fb_w; sc.height = g_dk.fb_h;
            dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
            dkCmdBufClearColorFloat(g_dk.cb, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
        } else {
            dkCmdBufDiscardColor(g_dk.cb, 0);
        }

        /* Choose leanest specialized present shader (zero dead bars() in hot FXAA path). */
        {
            int use_vs_present = 1;
            if (do_fill && !g_dk.steady_on) {
                fxaa_fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_PRESENT_BARS, DK_STAGE_FRAGMENT);
                use_vs_present = 0;
            } else if (g_dk.fxaa_on) {
                fxaa_fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_PRESENT_FXAA, DK_STAGE_FRAGMENT);
            } else {
                fxaa_fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_PRESENT_FAST, DK_STAGE_FRAGMENT);
            }
            if (!fxaa_fs) {
                fxaa_fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_PRESENT_FXAA, DK_STAGE_FRAGMENT);
                use_vs_present = 1;
            }

            if (fxaa_fs) {
                uint32_t flags = (do_fill ? 1u : 0u)
                               | ((do_fill && g_dk.steady_on) ? 2u : 0u)
                               | (g_dk.fxaa_on ? 4u : 0u)
                               | (g_dk.flip_y ? 8u : 0u);
                const DkShader *pres_vs = use_vs_present
                    ? dk_shader_fixed(g_dk.sh, DK_SH_VS_PRESENT, DK_STAGE_VERTEX) : NULL;
                memset(&u, 0, sizeof(u));
                u.p0[0] = 1.0f / (float)s->pw;
                u.p0[1] = 1.0f / (float)s->ph;
                u.p0[2] = ((float)sw - 0.5f) / (float)s->pw;
                u.p0[3] = ((float)s->ph - 0.5f) / (float)s->ph;
                memcpy(u.p1, full, 16);
                memcpy(u.p2, crop, 16);
                u.p3[0] = band[0];
                u.p3[1] = band[1];
                u.p3[2] = g_dk.sharpen > 0.0f ? (1.0f / (8.0f + (5.0f - 8.0f) * g_dk.sharpen)) : 0.0f;
                u.p3[3] = (float)flags;

                hs[0] = dkMakeTextureHandle(s->desc_id, dk_tex_default_sampler(g_dk.tex));
                hs[1] = dkMakeTextureHandle(g_dk.steady_on ? g_dk.steady_desc[g_dk.steady_cur] : dk_tex_white_desc(g_dk.tex),
                                            dk_tex_default_sampler(g_dk.tex));
                if (pres_vs)
                    draw_present_rect(pres_vs, fxaa_fs, rect[0], rect[1], (uint32_t)rect[2], (uint32_t)rect[3], &u, hs[0], hs[1]);
                else
                    draw_fullscreen_rect(fxaa_fs, rect[0], rect[1], (uint32_t)rect[2], (uint32_t)rect[3], &u, hs, 2);
            }
        }
    } else {
        dkCmdBufBindRenderTargets(g_dk.cb, &fbv, 1, NULL);
        sc.x = 0; sc.y = 0; sc.width = g_dk.fb_w; sc.height = g_dk.fb_h;
        dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
        dkCmdBufClearColorFloat(g_dk.cb, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
        if ((ph_fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_PLACEHOLDER, DK_STAGE_FRAGMENT)) != NULL) {
            DkFixedUniforms u;
            memset(&u, 0, sizeof(u));
            u.p0[0] = 0.05f; u.p0[1] = 0.05f; u.p0[2] = 0.08f; u.p0[3] = 1.0f;
            draw_fullscreen_pass(ph_fs, g_dk.fb_w, g_dk.fb_h, &u, NULL, 0);
        }
    }

    if (g_dk.cmd_used[g_dk.slot] > g_dk.stat_cmd_peak)
        g_dk.stat_cmd_peak = g_dk.cmd_used[g_dk.slot];
    if (g_dk.swap_interval_auto && g_dk.swapchain) {
        uint32_t want_si = __atomic_load_n(&g_dk.want_swap_interval, __ATOMIC_RELAXED);
        if (want_si != g_dk.swap_interval) {
            dkSwapchainSetSwapInterval(g_dk.swapchain, want_si);
            g_dk.swap_interval = want_si;
        }
    }
    cmdbuf_submit_flush(1);
    if (dk_check_queue("present"))
        dkQueuePresentImage(g_dk.queue, g_dk.swapchain, img_slot);

    saltynx_heartbeat(g_dk.fb_w, g_dk.fb_h);
    if (g_dk.perf_on) {
        uint64_t pnow = armGetSystemTick();
        uint64_t pfreq = armGetSystemTickFreq();
        if (g_dk.pace_prev_tick && pfreq) {
            float dt_ms = (float)((double)(pnow - g_dk.pace_prev_tick) * 1000.0 / (double)pfreq);
            if (dt_ms < 250.0f) {
                if (g_dk.pace_n < 256u)
                    g_dk.pace_ms[g_dk.pace_n++] = dt_ms;
                if (dt_ms > 40.0f || dt_ms < 25.0f)
                    g_dk.pace_jitter++;
            }
        }
        g_dk.pace_prev_tick = pnow;
    }
    g_dk.slot = (g_dk.slot + 1u) % DK_FRAMES;
    g_dk.frame_id++;
    __atomic_add_fetch(&g_dk.stat_frames, 1, __ATOMIC_RELAXED);

    /* Lightweight 1 Hz SaltyNX update (works even when MC3_PERF is off). */
    {
        static uint64_t snx_last_tick;
        static uint32_t snx_last_frame;
        static double   snx_hist[10];
        static int      snx_hist_pos, snx_hist_n;
        uint64_t now = armGetSystemTick();
        uint64_t freq = armGetSystemTickFreq();
        if (snx_last_tick == 0) {
            snx_last_tick = now;
            snx_last_frame = g_dk.frame_id;
        } else if (freq && (now - snx_last_tick) >= freq) {
            double dt = (double)(now - snx_last_tick) / (double)freq;
            double fps = (double)(g_dk.frame_id - snx_last_frame) / dt;
            double sum = 0.0;
            int k;
            snx_hist[snx_hist_pos] = fps;
            snx_hist_pos = (snx_hist_pos + 1) % 10;
            if (snx_hist_n < 10) snx_hist_n++;
            for (k = 0; k < snx_hist_n; k++) sum += snx_hist[k];
            saltynx_update(fps, sum / (double)snx_hist_n, g_dk.fb_w, g_dk.fb_h, (uint64_t)g_dk.frame_id);
            snx_last_tick = now;
            snx_last_frame = g_dk.frame_id;
        }
    }

    /* Detect handheld <-> docked transitions (or ReverseNX-RT toggle) cleanly
     * between frames so the very next frame allocates at the new resolution. */
    {
        int want_docked = dk_query_docked();
        if (want_docked != g_dk.docked)
            dk_reconfigure_display(want_docked);
    }
    if (g_dk.perf_on)
        g_dk.prof_flip += armGetSystemTick() - t0;
}

static void dk_flush(void)
{
    if (g_dk.inited && g_dk.cmd_open)
        cmdbuf_flush_midframe();
}

static void dk_prepare(void)
{
    (void)dk_init();
}

static const Nv2aBackend s_backend_dk = {
    dk_clear,
    NULL,
    dk_flip,
    dk_draw_raw,
    NV2A_BACKEND_RAW_DIRECT | NV2A_BACKEND_NO_CULL | NV2A_BACKEND_NO_TRIVIAL_IDX,
    dk_prepare,
    dk_blit,
    dk_flush,
};

/* ── Public API (mirrors nv2a_gl.h) ────────────────────────────────── */

void nv2a_dk_install(void)
{
    nv2a_backend_register(&s_backend_dk);
    fprintf(stderr, "  [DK] NV2A native Deko3D renderer registered (no Mesa/EGL/GL)\n");
}

uint32_t nv2a_dk_frame_count(void)
{
    return __atomic_load_n(&g_dk.stat_frames, __ATOMIC_RELAXED);
}

void nv2a_dk_queue_stats(double secs, int *dk_idle_pct, int *exec_wait_pct)
{
    (void)secs;
    if (dk_idle_pct) *dk_idle_pct = 0;
    if (exec_wait_pct) *exec_wait_pct = 0;
}

void nv2a_dk_prof_stats(double secs, char *out, size_t n)
{
    extern void nv2a_pb_prof_stats(uint32_t dframes, char *out, size_t n);
    static uint32_t last_frames;
    uint32_t cur_frames = __atomic_load_n(&g_dk.stat_frames, __ATOMIC_RELAXED);
    uint32_t dframes = cur_frames - last_frames;
    uint32_t loaded = 0, total = 0, miss = 0, cused = 0, ccap = 0;
    uint32_t tx_st = 0, tx_fast = 0, tx_hs = 0, tx_hf = 0, tx_up = 0;
    char pb_buf[256];
    char pace_buf[96] = "";
    uint64_t freq = armGetSystemTickFreq();
    double to_ms = (dframes > 0 && freq > 0) ? (1000.0 / ((double)freq * (double)dframes)) : 0.0;
    double ms_sf = (double)g_dk.prof_surf * to_ms;
    double ms_tx = (double)g_dk.prof_tex  * to_ms;
    double ms_sh = (double)g_dk.prof_sh   * to_ms;
    double ms_vx = (double)g_dk.prof_vtx  * to_ms;
    double ms_ub = (double)g_dk.prof_ubo  * to_ms;
    double ms_st = (double)g_dk.prof_st   * to_ms;
    double ms_dr = (double)g_dk.prof_draw * to_ms;
    double ms_cl = (double)g_dk.prof_clr  * to_ms;
    double ms_fl = (double)g_dk.prof_flip * to_ms;
    double ms_tot = ms_sf + ms_tx + ms_sh + ms_vx + ms_ub + ms_st + ms_dr + ms_cl + ms_fl;
    last_frames = cur_frames;
    if (!out || n == 0)
        return;
    if (g_dk.pace_n > 0) {
        uint32_t pn = g_dk.pace_n, i, j;
        float arr[256];
        memcpy(arr, g_dk.pace_ms, pn * sizeof(float));
        for (i = 1; i < pn; i++) {
            float v = arr[i];
            j = i;
            while (j > 0 && arr[j - 1] > v) { arr[j] = arr[j - 1]; j--; }
            arr[j] = v;
        }
        snprintf(pace_buf, sizeof(pace_buf), " pace=%.1f(%.1f/%.1f/%.1f j=%u)",
                 arr[pn / 2u], arr[0], arr[(pn * 95u) / 100u], arr[pn - 1u], g_dk.pace_jitter);
        g_dk.pace_n = 0;
        g_dk.pace_jitter = 0;
    }
    dk_shader_stats(g_dk.sh, &loaded, &total, &miss, &cused, &ccap);
    dk_tex_take_stats(g_dk.tex, &tx_st, &tx_fast, &tx_hs, &tx_hf, &tx_up);
    nv2a_pb_prof_stats(dframes, pb_buf, sizeof(pb_buf));
    if (__builtin_expect(g_dk.svbo_audit, 0))
        fprintf(stderr, "  [SVBO-AUDIT] total stale_svbo=%u stale_vcache=%u\n",
                g_dk.stat_svbo_stale, g_dk.stat_vcache_stale);
    snprintf(out, n,
             "DK %.1f/s %ux%u%s dr=%u(ez=%u lz=%u sub=%u) rb=%u zc=%u cl=%u bl=%u up=%uK/%uK svbo=%uK(h=%u f=%u) cmd=%uK vsc=%u/%u pool=%uK sh=%u/%u m=%u exec=%d%% | cpu=%.2fms/f(sf=%.2f tx=%.2f sh=%.2f vx=%.2f ub=%.2f st=%.2f dr=%.2f cl=%.2f fl=%.2f) tx(st=%u fa=%u hs=%u hf=%u up=%u) | %s",
             secs > 0.0 ? (double)dframes / secs : 0.0,
             g_dk.fb_w, g_dk.fb_h, pace_buf,
             g_dk.stat_draws, g_dk.stat_ez_draws, g_dk.stat_at_draws, g_dk.stat_submits,
             g_dk.stat_rt_barriers, g_dk.stat_zconv,
             g_dk.stat_clears, g_dk.stat_blits,
             g_dk.stat_up_peak >> 10, g_dk.upload.slot_size >> 10,
             g_dk.svbo_off >> 10, g_dk.stat_svbo_hits, g_dk.stat_svbo_flips,
             g_dk.stat_cmd_peak >> 10,
             g_dk.stat_vsc_hits, g_dk.stat_vsc_miss,
             g_dk.img_pool.off >> 10,
             loaded, total, miss, nv2a_exec_busy_percent(),
             ms_tot, ms_sf, ms_tx, ms_sh, ms_vx, ms_ub, ms_st, ms_dr, ms_cl, ms_fl,
             tx_st, tx_fast, tx_hs, tx_hf, tx_up, pb_buf);
    g_dk.stat_draws = 0;
    g_dk.stat_ez_draws = 0;
    g_dk.stat_at_draws = 0;
    g_dk.stat_rt_barriers = 0;
    g_dk.stat_submits = 0;
    g_dk.stat_svbo_hits = 0;
    g_dk.stat_clears = 0;
    g_dk.stat_blits = 0;
    g_dk.stat_sgn_draws = 0;
    g_dk.stat_cz_loads = 0;
    g_dk.stat_zconv = 0;
    g_dk.stat_up_peak = 0;
    g_dk.stat_up_drops = 0;
    g_dk.stat_cmd_peak = 0;
    g_dk.stat_vsc_hits = 0;
    g_dk.stat_vsc_miss = 0;
    g_dk.prof_surf = 0;
    g_dk.prof_tex = 0;
    g_dk.prof_sh = 0;
    g_dk.prof_vtx = 0;
    g_dk.prof_ubo = 0;
    g_dk.prof_st = 0;
    g_dk.prof_draw = 0;
    g_dk.prof_clr = 0;
    g_dk.prof_flip = 0;
}

void nv2a_dk_prewarm_start(void)
{
    /* All DKSH modules are precompiled offline in mc3dub.dkpk. */
}

void nv2a_dk_fill_hold(int delta)
{
    __atomic_add_fetch(&g_dk.fill_hold, delta, __ATOMIC_RELAXED);
}

void nv2a_dk_fill_freeze(int delta)
{
    __atomic_add_fetch(&g_dk.fill_freeze, delta, __ATOMIC_RELAXED);
}

void nv2a_dk_note_flip_vblanks(uint32_t delta_vb)
{
    if (!g_dk.swap_interval_auto)
        return;
    if (delta_vb == 1u) {
        g_dk.flip_vb2_streak = 0;
        if (++g_dk.flip_vb1_streak >= 4u)
            __atomic_store_n(&g_dk.want_swap_interval, 1u, __ATOMIC_RELAXED);
    } else if (delta_vb >= 2u) {
        g_dk.flip_vb1_streak = 0;
        if (++g_dk.flip_vb2_streak >= 2u)
            __atomic_store_n(&g_dk.want_swap_interval, 2u, __ATOMIC_RELAXED);
    }
}

void nv2a_dk_movie_frame(uint32_t va, uint32_t w, uint32_t h,
                         const uint8_t *y, int ys, const uint8_t *u, int us,
                         const uint8_t *v, int vs, const float m[12], float alpha)
{
    if (!y || !u || !v || w < 2 || h < 2 || ys <= 0 || us <= 0 || vs <= 0)
        return;
    pthread_mutex_lock(&g_mv_lock);
    g_mv.active = 1;
    g_mv.va = va;
    g_mv.w = w;
    g_mv.h = h;
    g_mv.ys = ys;
    g_mv.us = us;
    g_mv.vs = vs;
    memcpy(g_mv.m, m, sizeof(g_mv.m));
    g_mv.alpha = alpha;

    {
        size_t yn = (size_t)ys * h;
        size_t un = (size_t)us * (h / 2u);
        size_t vn = (size_t)vs * (h / 2u);
        g_mv.y = (uint8_t *)realloc(g_mv.y, yn);
        g_mv.u = (uint8_t *)realloc(g_mv.u, un);
        g_mv.v = (uint8_t *)realloc(g_mv.v, vn);
        if (g_mv.y && g_mv.u && g_mv.v) {
            memcpy(g_mv.y, y, yn);
            memcpy(g_mv.u, u, un);
            memcpy(g_mv.v, v, vn);
            g_mv.dirty = 1;
        }
    }
    pthread_mutex_unlock(&g_mv_lock);
}

void nv2a_dk_movie_end(uint32_t va)
{
    pthread_mutex_lock(&g_mv_lock);
    if (g_mv.va == va) {
        g_mv.active = 0;
        g_mv.shown = 0;
        g_mv.dirty = 0;
    }
    pthread_mutex_unlock(&g_mv_lock);
}

int nv2a_dk_movie_shown(uint32_t va)
{
    int r;
    pthread_mutex_lock(&g_mv_lock);
    r = (g_mv.active && g_mv.va == va && g_mv.shown);
    pthread_mutex_unlock(&g_mv_lock);
    return r;
}
