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
 *   - 256-byte UBO alignment; small updates via dkCmdBufPushConstants (<= 1 KiB).
 *   - OriginUpperLeft + DepthZeroToOne; present shader flips Y for NWindow.
 *   - Features: render scale/square pixels, per-zeta Z24S8, DXT/cubemaps,
 *     texture hashing, color_to_depth, zconv, signed-blend two-pass, 2D blits,
 *     movie YUV upscale, FXAA/CAS sharpen/4:3 fill, fill_steady, MC3_PERF.
 *
 * Credits: Renut / masterspike52 (Deko3D architecture reference),
 *          devkitPro / fincs (deko3d & uam), sp00nznet (xboxrecomp),
 *          EN07Z (mc3dub-nx), antoxa2584x (nfsu2-sw).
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

#ifndef XBOXRECOMP_APP_NAME
#  define XBOXRECOMP_APP_NAME "mcdub3remix-nx"
#endif

/* ── Pool sizes (Switch 4 GiB title-takeover budget) ───────────────── */
#define DK_FRAMES        3u
#define DK_CODE_MEM_SZ   (16u << 20)   /* 16 MiB shader code block */
#define DK_DESC_MEM_SZ   (256u << 10)  /* 256 KiB image+sampler descriptor sets */
#define DK_CMD_MEM_SZ    (36u << 20)   /* 36 MiB command memory (12 MiB / frame) */
#define DK_UPLOAD_MEM_SZ (96u << 20)   /* 96 MiB streaming/staging ring (32 MiB / slot) */
#define DK_IMG_POOL_SZ   (192u << 20)  /* 192 MiB GPU image pool (safe for hardware) */
#define DK_FB_W          1280u
#define DK_FB_H          720u
#define DK_PUSH_CHUNK    1024u         /* Ryujinx constant-update staging friendly */
/* deko3d 0.5.0 dkCmdBufBindVtxBuffers reserves 5 words/buf and writes 6;
 * leaving 256 B slack per slice avoids writing past piece end (thug2-nx). */
#define DK_CMD_SLACK     256u
#define DK_CMD_PIECE     (64u << 10)
#define DK_MAX_CMD_OVERFLOW 16u

typedef struct {
    uint32_t   magic, xform, vp_start, slots;
    Nv2aPshKey pk;
    uint32_t   prog[136][4];
} DkProgRec;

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
    DkFence        frame_fences[DK_FRAMES];
    uint32_t       slot;
    uint32_t       frame_id;
    int            cmd_open;
    uint32_t       cmd_used[DK_FRAMES];
    DkMemBlock     cmd_overflow[DK_FRAMES][DK_MAX_CMD_OVERFLOW];
    uint32_t       cmd_overflow_sz[DK_FRAMES][DK_MAX_CMD_OVERFLOW];
    uint32_t       cmd_overflow_used[DK_FRAMES];

    /* Barrier/cache tracking (SpiderMan2 dk_gl.cpp + thug2-nx dk_core.cpp). */
    int            pending_render;
    int            pending_transfer;
    int            gpu_faulted;

    /* Fixed UBO GPU addresses (aligned to 256 B) for dkCmdBufPushConstants. */
    DkMemBlock     ubo_mem;
    DkGpuAddr      ubo_vs_gpu;
    DkGpuAddr      ubo_vsc_gpu;
    DkGpuAddr      ubo_fs_gpu;
    DkGpuAddr      ubo_fix_gpu;

    /* Auxiliary surfaces (zconv scratch, fill_steady 1x1 ping-pong). */
    DkImage        zconv_img;
    DkImageView    zconv_view;
    uint32_t       zconv_desc;
    uint32_t       zconv_w, zconv_h;
    uint32_t       zconv_off, zconv_bytes;
    int            zconv_abgr;

    DkImage        steady_img[2];
    DkImageView    steady_view[2];
    uint32_t       steady_desc[2];
    int            steady_cur;
    int            steady_on;

    /* Settings */
    float          scale;
    int            square;
    int            fxaa_on;
    float          sharpen;
    int            fill_on;
    int            mips_on;
    float          aniso;
    float          lod_bias;
    int            color_z_on;
    int            ztex_on;
    int            sgn_on;
    int            movie_hd;
    float          movie_scale;
    int            flip_y;

    /* Per-submission vertex-program constant cache (avoids 3 KiB push per draw). */
    int            vsc_valid;
    uint32_t       vsc_last_count;
    float          vsc_last[192u * 4u];

    /* Fill control */
    volatile int   fill_hold;
    volatile int   fill_freeze;

    /* Last shown surface for present */
    DkSurf        *last_surf;

    /* Per-frame upload dedup cache (keyed by vtx_epoch + guest ptr + size). */
    struct {
        uint32_t       epoch;
        const uint8_t *ptr;
        uint32_t       stride;
        uint32_t       bytes;
        DkGpuAddr      gpu;
    } vcache[512];
    uint32_t       vcache_used;
    uint32_t       vcache_epoch;

    /* Stats */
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
} g_dk;

/* Movie YUV frame staging (written by Bink decode thread, read by render thread). */
static pthread_mutex_t g_mv_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int      active;
    uint32_t va, w, h;
    uint8_t *y, *u, *v;
    int      ys, us, vs;
    float    m[12];
    float    alpha;
    uint32_t tex_fmt;
    int      shown;
    int      dirty;
    DkImage     img_y, img_u, img_v, out_img;
    DkImageView view_y, view_u, view_v, out_view;
    uint32_t    desc_y, desc_u, desc_v, out_desc;
    uint32_t    off_y, sz_y, off_u, sz_u, off_v, sz_v, off_out, sz_out;
    uint32_t    alloc_w, alloc_h;
} g_mv;

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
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

static void emit_barrier(DkBarrier mode, uint32_t inv)
{
    if (mode == DkBarrier_Full && g_dk.pending_render)
        dkCmdBufTiledCacheOp(g_dk.cb, DkTiledCacheOp_Flush);
    dkCmdBufBarrier(g_dk.cb, mode, inv);
    if (mode != DkBarrier_None) {
        g_dk.pending_render = 0;
        if (mode == DkBarrier_Full)
            g_dk.pending_transfer = 0;
    }
}

static void sync_gpu_caches(int need_full)
{
    uint32_t inv = 0;
    DkBarrier mode = DkBarrier_None;
    if (dk_tex_take_transfers_dirty(g_dk.tex))
        g_dk.pending_transfer = 1;
    if (dk_tex_take_descs_dirty(g_dk.tex))
        inv |= DkInvalidateFlags_Descriptors;
    if (dk_shader_take_code_dirty(g_dk.sh))
        inv |= DkInvalidateFlags_Shader;
    if (need_full || g_dk.pending_transfer) {
        mode = DkBarrier_Full;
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
    dk_img_pool_drain_slot(&g_dk.img_pool, g_dk.slot);
    dkCmdBufClear(g_dk.cb);
    dkCmdBufAddMemory(g_dk.cb, g_dk.cmd_mem, g_dk.slot * slot_sz, first_sz - DK_CMD_SLACK);
    g_dk.cmd_used[g_dk.slot] = first_sz;
    g_dk.cmd_overflow_used[g_dk.slot] = 0;
    dk_upload_begin_slot(&g_dk.upload, g_dk.slot);
    g_dk.vcache_used = 0;
    g_dk.vsc_valid = 0;
    dk_tex_bind_sets(g_dk.tex, g_dk.cb);
    dk_tex_ensure_uploaded(g_dk.tex, g_dk.cb, &g_dk.upload);
    g_dk.pending_render = 0;
    g_dk.pending_transfer = 0;
    g_dk.cmd_open = 1;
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
    g_dk.cmd_open = 0;
}

static int dk_init(void)
{
    DkDeviceMaker dm;
    DkQueueMaker qm;
    DkCmdBufMaker cbm;
    DkMemBlockMaker mm;
    DkImageLayoutMaker lm;
    DkImageLayout fb_layout;
    DkSwapchainMaker scm;
    const DkImage *fb_ptrs[DK_FRAMES];
    uint32_t fb_sz, fb_align, i;
    const char *e;
    char pack_path[512];
    char miss_path[512];

    if (g_dk.inited)
        return 1;
    if (g_dk.failed)
        return 0;

    /* Read runtime settings (compatible with mcdub3_env.txt). */
    e = getenv("RECOMP_GL_SCALE");     g_dk.scale = e ? (float)atof(e) : 1.0f;
    if (g_dk.scale < 0.5f) g_dk.scale = 0.5f;
    if (g_dk.scale > 5.0f) g_dk.scale = 5.0f;
    e = getenv("RECOMP_GL_SQUARE");    g_dk.square = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_FXAA");      g_dk.fxaa_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_SHARPEN");   g_dk.sharpen = e ? (float)atof(e) : 0.5f;
    if (g_dk.sharpen < 0.0f) g_dk.sharpen = 0.0f;
    if (g_dk.sharpen > 1.0f) g_dk.sharpen = 1.0f;
    e = getenv("RECOMP_GL_FILL");      g_dk.fill_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_FILL_STEADY"); g_dk.steady_on = (e && e[0] == '1');
    e = getenv("RECOMP_GL_MIPS");      g_dk.mips_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_ANISO");     g_dk.aniso = e ? (float)atof(e) : 4.0f;
    e = getenv("RECOMP_GL_LOD_BIAS");  g_dk.lod_bias = e ? (float)atof(e) : -0.25f;
    e = getenv("RECOMP_GL_COLOR_Z");   g_dk.color_z_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_DEPTH_TEX"); g_dk.ztex_on = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_SIGNED_BLEND"); g_dk.sgn_on = !(e && e[0] == '0');
    e = getenv("MC3_MOVIE_HD");        g_dk.movie_hd = !(e && e[0] == '0');
    e = getenv("RECOMP_GL_MOVIE_SCALE"); g_dk.movie_scale = e ? (float)atof(e) : 2.0f;
    e = getenv("RECOMP_DK_FLIP_Y");    g_dk.flip_y = (e && e[0] == '1');

    /* 1. Device: OriginUpperLeft + DepthZeroToOne. */
    dkDeviceMakerDefaults(&dm);
    dm.cbDebug = dk_debug_cb;
    dm.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
    g_dk.dev = dkDeviceCreate(&dm);
    if (!g_dk.dev) {
        fprintf(stderr, "  [DK] dkDeviceCreate failed\n");
        g_dk.failed = 1;
        return 0;
    }

    /* 2. Queue with Zcull enabled. */
    dkQueueMakerDefaults(&qm, g_dk.dev);
    qm.flags = DkQueueFlags_Graphics | DkQueueFlags_MediumPrio | DkQueueFlags_EnableZcull;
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

    dkMemBlockMakerDefaults(&mm, g_dk.dev, 0x4000u); /* 16 KiB UBO bank (all 256 B aligned) */
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit;
    g_dk.ubo_mem = dkMemBlockCreate(&mm);

    if (!g_dk.code_mem || !g_dk.desc_mem || !g_dk.cmd_mem || !g_dk.ubo_mem ||
        !dk_upload_init(&g_dk.upload, g_dk.dev, DK_UPLOAD_MEM_SZ, DK_FRAMES) ||
        !dk_img_pool_init(&g_dk.img_pool, g_dk.dev, DK_IMG_POOL_SZ)) {
        fprintf(stderr, "  [DK] MemBlock allocation failed\n");
        g_dk.failed = 1;
        return 0;
    }

    {
        DkGpuAddr base = dkMemBlockGetGpuAddr(g_dk.ubo_mem);
        g_dk.ubo_vs_gpu  = base + 0x0000u; /* 512 B */
        g_dk.ubo_vsc_gpu = base + 0x0400u; /* 3072 B */
        g_dk.ubo_fs_gpu  = base + 0x1000u; /* 512 B */
        g_dk.ubo_fix_gpu = base + 0x1400u; /* 256 B */
    }

    /* 4. Descriptor sets & texture cache. */
    {
        uint32_t img_sz = align_up(DK_MAX_IMG_DESCS * 32u, DK_IMAGE_DESCRIPTOR_ALIGNMENT);
        if (!dk_tex_cache_init(&g_dk.tex, g_dk.dev, &g_dk.img_pool, g_dk.desc_mem, 0, img_sz)) {
            fprintf(stderr, "  [DK] dk_tex_cache_init failed\n");
            g_dk.failed = 1;
            return 0;
        }
    }
    dk_surf_cache_init(&g_dk.surf, g_dk.dev, &g_dk.img_pool, g_dk.tex, g_dk.scale, g_dk.square);

    /* 5. Precompiled DKSH shader pack. */
    e = getenv("RECOMP_DK_PACK");
    if (e && *e)
        snprintf(pack_path, sizeof pack_path, "%s", e);
    else
        snprintf(pack_path, sizeof pack_path, "sdmc:/switch/%s/shaders/mc3dub.dkpk", XBOXRECOMP_APP_NAME);
    snprintf(miss_path, sizeof miss_path, "sdmc:/switch/%s/progcache_missing.bin", XBOXRECOMP_APP_NAME);
    dk_shader_cache_init(&g_dk.sh, g_dk.code_mem, pack_path, miss_path);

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

    /* 7. Swapchain on NWindow (triple-buffered RGBA8_Unorm).
     * Avoid HwCompression on fb_imgs so deko3d 0.5.0's Queue::decompressSurface
     * (which writes SetWindowOriginMode::LowerLeft) never runs on present, and
     * explicitly clear any stale HAL_TRANSFORM_FLIP_V left on NWindow because
     * deko3d 0.5.0 dk_swapchain.cpp only sets transform for OriginLowerLeft. */
    {
        NWindow *nwin = nwindowGetDefault();
        fprintf(stderr, "  [DK] nwindow initial transform=%u sticky=%u flip_y=%d\n",
                nwin ? nwin->transform : 0u,
                nwin ? nwin->sticky_transform : 0u,
                g_dk.flip_y);
        if (nwin) {
            nwindowSetDimensions(nwin, DK_FB_W, DK_FB_H);
            nwindowSetTransform(nwin, 0);
        }
    }
    dkImageLayoutMakerDefaults(&lm, g_dk.dev);
    lm.type = DkImageType_2D;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine;
    lm.dimensions[0] = DK_FB_W;
    lm.dimensions[1] = DK_FB_H;
    lm.mipLevels = 1;
    dkImageLayoutInitialize(&fb_layout, &lm);
    fb_sz = (uint32_t)dkImageLayoutGetSize(&fb_layout);
    fb_align = dkImageLayoutGetAlignment(&fb_layout);
    for (i = 0; i < DK_FRAMES; i++) {
        uint32_t off = dk_img_pool_alloc(&g_dk.img_pool, fb_sz, fb_align);
        if (off == UINT32_MAX) {
            fprintf(stderr, "  [DK] out of image pool for swapchain fb %u\n", i);
            g_dk.failed = 1;
            return 0;
        }
        dkImageInitialize(&g_dk.fb_imgs[i], &fb_layout, g_dk.img_pool.mem, off);
        dkImageViewDefaults(&g_dk.fb_views[i], &g_dk.fb_imgs[i]);
        fb_ptrs[i] = &g_dk.fb_imgs[i];
    }
    dkSwapchainMakerDefaults(&scm, g_dk.dev, nwindowGetDefault(), fb_ptrs, DK_FRAMES);
    g_dk.swapchain = dkSwapchainCreate(&scm);
    if (!g_dk.swapchain) {
        fprintf(stderr, "  [DK] dkSwapchainCreate failed\n");
        g_dk.failed = 1;
        return 0;
    }
    dkSwapchainSetSwapInterval(g_dk.swapchain, 1);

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
    fprintf(stderr, "  [DK] native Deko3D renderer ready (%ux%u, scale=%g, fxaa=%d, sharpen=%g)\n",
            DK_FB_W, DK_FB_H, g_dk.scale, g_dk.fxaa_on, g_dk.sharpen);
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
        push_ubo(g_dk.cb, g_dk.ubo_fix_gpu, sizeof(*u), u);
        dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Fragment, DK_UBO_FIXED,
                                  g_dk.ubo_fix_gpu, sizeof(*u));
    }
    if (nhandles > 0)
        dkCmdBufBindTextures(g_dk.cb, DkStage_Fragment, 0, handles, nhandles);
    dkCmdBufDraw(g_dk.cb, DkPrimitive_Triangles, 3, 1, 0, 0);
}

static void draw_fullscreen_pass(const DkShader *fs, uint32_t w, uint32_t h,
                                 const DkFixedUniforms *u,
                                 const DkResHandle *handles, uint32_t nhandles)
{
    draw_fullscreen_rect(fs, 0, 0, w, h, u, handles, nhandles);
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

    emit_barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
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
    g_dk.stat_cz_loads++;
}

static uint32_t zconv_pass(const DkSurf *zs, int abgr)
{
    const DkShader *fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_ZCONV, DK_STAGE_FRAGMENT);
    const DkImageView *cv;
    DkFixedUniforms u;
    DkResHandle h;

    if (!fs || !zs->is_depth)
        return dk_tex_white_desc(g_dk.tex);
    if (!g_dk.zconv_desc || g_dk.zconv_w != zs->pw || g_dk.zconv_h != zs->ph) {
        DkImageLayoutMaker lm;
        DkImageLayout layout;
        uint32_t off;
        dkImageLayoutMakerDefaults(&lm, g_dk.dev);
        lm.type = DkImageType_2D;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.flags = DkImageFlags_UsageRender | DkImageFlags_HwCompression;
        lm.dimensions[0] = zs->pw;
        lm.dimensions[1] = zs->ph;
        dkImageLayoutInitialize(&layout, &lm);
        uint32_t zsz = (uint32_t)dkImageLayoutGetSize(&layout);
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
        if (!g_dk.zconv_desc)
            g_dk.zconv_desc = dk_tex_alloc_desc(g_dk.tex);
        dk_tex_write_img_desc(g_dk.tex, g_dk.zconv_desc, &g_dk.zconv_view);
        g_dk.zconv_w = zs->pw;
        g_dk.zconv_h = zs->ph;
    }

    dkCmdBufBarrier(g_dk.cb, DkBarrier_Fragments, DkInvalidateFlags_Image);
    cv = &g_dk.zconv_view;
    dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, NULL);
    memset(&u, 0, sizeof(u));
    u.p0[0] = abgr ? 1.0f : 0.0f;
    h = dkMakeTextureHandle(zs->z_desc_id, dk_tex_default_sampler(g_dk.tex));
    draw_fullscreen_pass(fs, zs->pw, zs->ph, &u, &h, 1);
    dkCmdBufBarrier(g_dk.cb, DkBarrier_Fragments, DkInvalidateFlags_Image);
    g_dk.stat_zconv++;
    return g_dk.zconv_desc;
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
    if (g_mv.dirty && !g_mv.y) {
        pthread_mutex_unlock(&g_mv_lock);
        return;
    }
    if (g_mv.alloc_w != mw || g_mv.alloc_h != mh) {
        DkImageLayoutMaker lm;
        DkImageLayout ly, lc, lo;
        uint32_t ow = (uint32_t)((float)mw * g_dk.movie_scale + 0.5f);
        uint32_t oh = (uint32_t)((float)mh * g_dk.movie_scale + 0.5f);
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

        uint32_t sy = (uint32_t)dkImageLayoutGetSize(&ly);
        uint32_t sc = (uint32_t)dkImageLayoutGetSize(&lc);
        uint32_t so = (uint32_t)dkImageLayoutGetSize(&lo);
        if (g_mv.sz_y)   dk_img_pool_defer_free(&g_dk.img_pool, g_mv.off_y, g_mv.sz_y);
        if (g_mv.sz_u)   dk_img_pool_defer_free(&g_dk.img_pool, g_mv.off_u, g_mv.sz_u);
        if (g_mv.sz_v)   dk_img_pool_defer_free(&g_dk.img_pool, g_mv.off_v, g_mv.sz_v);
        if (g_mv.sz_out) dk_img_pool_defer_free(&g_dk.img_pool, g_mv.off_out, g_mv.sz_out);
        g_mv.sz_y = g_mv.sz_u = g_mv.sz_v = g_mv.sz_out = 0;
        uint32_t oy = dk_img_pool_alloc(&g_dk.img_pool, sy, dkImageLayoutGetAlignment(&ly));
        uint32_t ou = dk_img_pool_alloc(&g_dk.img_pool, sc, dkImageLayoutGetAlignment(&lc));
        uint32_t ov = dk_img_pool_alloc(&g_dk.img_pool, sc, dkImageLayoutGetAlignment(&lc));
        uint32_t oo = dk_img_pool_alloc(&g_dk.img_pool, so, dkImageLayoutGetAlignment(&lo));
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
    /* Wait for the copy-engine Y/U/V uploads before sampling them. */
    sync_gpu_caches(1);
    cv = &g_mv.out_view;
    dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, NULL);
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

/* ── Nv2aBackend callbacks ─────────────────────────────────────────── */

static void dk_clear(const Nv2aSurface *s, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    DkSurf *cs, *zs = NULL;
    const DkImageView *cv, *zv = NULL;
    DkScissor sc;

    if (!dk_init())
        return;
    cmdbuf_begin_frame();

    cs = dk_surf_get_color(&g_dk.surf, s, s->color_va);
    if (!cs)
        return;
    if (rs && rs->zeta_va) {
        zs = dk_surf_get_depth(&g_dk.surf, rs->zeta_va, cs->w, cs->h, cs->pw, cs->ph);
        if (zs)
            zv = &zs->depth_view;
    }

    cv = &cs->color_view;
    dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, zv);
    sc.x = 0; sc.y = 0; sc.width = cs->pw; sc.height = cs->ph;
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);

    if (flags & 0xF0u) {
        uint32_t cmask = 0;
        float cr = (float)((argb >> 16) & 0xFF) / 255.0f;
        float cg = (float)((argb >> 8)  & 0xFF) / 255.0f;
        float cb = (float)(argb         & 0xFF) / 255.0f;
        float ca = (float)((argb >> 24) & 0xFF) / 255.0f;
        if (flags & 0x10u) cmask |= DkColorMask_R;
        if (flags & 0x20u) cmask |= DkColorMask_G;
        if (flags & 0x40u) cmask |= DkColorMask_B;
        if (flags & 0x80u) cmask |= DkColorMask_A;
        if (cmask)
            dkCmdBufClearColorFloat(g_dk.cb, 0, cmask, cr, cg, cb, ca);
        cs->drawn_seq = ++g_dk.surf.seq;
    }
    if ((flags & 0x3u) && zv) {
        float z = (float)(zstencil >> 8) / 16777215.0f;
        uint8_t st = (uint8_t)(zstencil & 0xFF);
        dkCmdBufClearDepthStencil(g_dk.cb, (flags & 0x1u) != 0, z,
                                  (flags & 0x2u) ? 0xFF : 0x00, st);
    }
    if (g_dk.upload.off > g_dk.stat_up_peak)
        g_dk.stat_up_peak = g_dk.upload.off;
    g_dk.pending_render = 1;
    if (cs->w >= 640u && cs->h >= 400u)
        g_dk.last_surf = cs;
    g_dk.stat_clears++;
}

static void build_psh_key(const uint32_t *r, Nv2aPshKey *k)
{
    int i;
    memset(k, 0, sizeof(*k));
    /* Exact NV097 combiner register offsets (matching nv2a_gl.c psh_key). */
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
}

static uint32_t dk_zmax_of(const uint32_t *r)
{
    return (((r[0x208 / 4] >> 4) & 0xFu) == 1u) ? 0xFFFFu : 0xFFFFFFu;
}

static void fill_vs_ubo(const Nv2aRawBatch *b, const DkSurf *cs, DkVsUniforms *u)
{
    const uint32_t *r = b->regs;
    float sx = (float)cs->pw / (float)cs->w;
    float sy = (float)cs->ph / (float)cs->h;
    float mv[16];
    int i, j;

    memset(u, 0, sizeof(*u));
    u->u_surf[0] = 2.0f / (float)cs->w;
    u->u_surf[1] = 2.0f / (float)cs->h;
    u->u_surf[2] = 1.0f / (float)dk_zmax_of(r);
    u->u_surf[3] = 0.5f - 0.5f / sx;
    u->u_aa[0] = b->aa_sx > 0.0f ? b->aa_sx : 1.0f;
    u->u_aa[1] = b->aa_sy > 0.0f ? b->aa_sy : 1.0f;
    u->u_aa[2] = 0.5f - 0.5f / sy;
    u->u_aa[3] = (float)b->xform;
    memcpy(u->u_vpoff, b->vp_offset, 16);
    memcpy(u->u_m, b->composite, 64);

    nv2a_ffp_fog_uniforms(r, mv, u->u_fogplane, u->u_fog0, u->u_fog1);
    memcpy(u->u_mv, mv, sizeof(mv));

    /* Texture matrices (identity when disabled for a stage). */
    for (i = 0; i < 4; i++) {
        uint32_t en = r[(0x420 + i * 4) / 4];
        if (en) {
            memcpy(u->u_tm[i * 4], &r[(0x6C0 + i * 0x40) / 4], 64);
        } else {
            for (j = 0; j < 4; j++)
                u->u_tm[i * 4 + j][j] = 1.0f;
        }
    }
}

static void fill_fs_ubo(const uint32_t *r, const float tscale[4][2], int sgn_pass, DkFsUniforms *u)
{
    int i;
    uint32_t c0, c1, fc0, fc1, fogc;

    memset(u, 0, sizeof(*u));
    for (i = 0; i < 4; i++) {
        u->u_tscale[i][0] = tscale[i][0];
        u->u_tscale[i][1] = tscale[i][1];
    }
    /* Exact NV097 combiner constant offsets (matching nv2a_gl.c). */
    for (i = 0; i < 8; i++) {
        c0 = r[0xA60 / 4 + i];
        c1 = r[0xA80 / 4 + i];
        u->u_c0[i][0] = (float)((c0 >> 16) & 0xFF) / 255.0f;
        u->u_c0[i][1] = (float)((c0 >> 8)  & 0xFF) / 255.0f;
        u->u_c0[i][2] = (float)(c0         & 0xFF) / 255.0f;
        u->u_c0[i][3] = (float)((c0 >> 24) & 0xFF) / 255.0f;
        u->u_c1[i][0] = (float)((c1 >> 16) & 0xFF) / 255.0f;
        u->u_c1[i][1] = (float)((c1 >> 8)  & 0xFF) / 255.0f;
        u->u_c1[i][2] = (float)(c1         & 0xFF) / 255.0f;
        u->u_c1[i][3] = (float)((c1 >> 24) & 0xFF) / 255.0f;
    }
    fc0 = r[0x1E20 / 4]; /* SPECULAR_FOG_FACTOR0 */
    fc1 = r[0x1E24 / 4]; /* SPECULAR_FOG_FACTOR1 */
    fogc = r[0x2A8 / 4]; /* R in the low byte (matching nv2a_gl.c) */
    u->u_fc0[0] = (float)((fc0 >> 16) & 0xFF) / 255.0f;
    u->u_fc0[1] = (float)((fc0 >> 8)  & 0xFF) / 255.0f;
    u->u_fc0[2] = (float)(fc0         & 0xFF) / 255.0f;
    u->u_fc0[3] = (float)((fc0 >> 24) & 0xFF) / 255.0f;
    u->u_fc1[0] = (float)((fc1 >> 16) & 0xFF) / 255.0f;
    u->u_fc1[1] = (float)((fc1 >> 8)  & 0xFF) / 255.0f;
    u->u_fc1[2] = (float)(fc1         & 0xFF) / 255.0f;
    u->u_fc1[3] = (float)((fc1 >> 24) & 0xFF) / 255.0f;
    u->u_fogcolor[0] = (float)(fogc         & 0xFF) / 255.0f;
    u->u_fogcolor[1] = (float)((fogc >> 8)  & 0xFF) / 255.0f;
    u->u_fogcolor[2] = (float)((fogc >> 16) & 0xFF) / 255.0f;
    u->u_fogcolor[3] = (float)((fogc >> 24) & 0xFF) / 255.0f;
    u->u_alpha_func = r[0x300 / 4] ? (int32_t)r[0x33C / 4] : 0x207;
    u->u_alpha_ref = (float)(r[0x340 / 4] & 0xFF); /* SET_ALPHA_REF (was 0x338!) */
    u->u_sgn = sgn_pass;
}

static void dk_rt_scale(uint32_t w, uint32_t h, uint32_t sw, uint32_t sh,
                        uint32_t aa_sx, uint32_t aa_sy, float scale[2])
{
    uint32_t lw = sw / (aa_sx ? aa_sx : 1u), lh = sh / (aa_sy ? aa_sy : 1u);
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
    sc->x = (uint32_t)((float)x0 * (float)s->pw / (float)s->w + 0.5f);
    sc->y = (uint32_t)((float)y0 * (float)s->ph / (float)s->h + 0.5f);
    sc->width = (uint32_t)((float)x1 * (float)s->pw / (float)s->w + 0.5f) - sc->x;
    sc->height = (uint32_t)((float)y1 * (float)s->ph / (float)s->h + 0.5f) - sc->y;
    if (sc->x >= s->pw) sc->x = 0;
    if (sc->y >= s->ph) sc->y = 0;
    if (sc->width == 0 || sc->x + sc->width > s->pw) sc->width = s->pw - sc->x;
    if (sc->height == 0 || sc->y + sc->height > s->ph) sc->height = s->ph - sc->y;
}

static void dk_draw_raw(const Nv2aRawBatch *b)
{
    DkSurf *cs, *zs = NULL, *col_as_z;
    const DkImageView *cv, *zv = NULL;
    Nv2aPshKey pk;
    uint64_t vs_key, fs_key;
    const DkShader *vs, *fs;
    const DkShader *shaders[2];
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
    uint32_t num_bufs = 0, a, i;
    DkGpuAddr idx_gpu = 0;

    if (!b || !b->vertex_count || !dk_init())
        return;
    cmdbuf_begin_frame();

    cs = dk_surf_get_color(&g_dk.surf, &b->surface, b->color_va);
    if (!cs)
        return;
    if (b->zeta_va) {
        zs = dk_surf_get_depth(&g_dk.surf, b->zeta_va, cs->w, cs->h, cs->pw, cs->ph);
        if (zs) {
            /* Headlights: if a colour surface at this VA was drawn since last load, decode into Z. */
            if (g_dk.color_z_on) {
                col_as_z = dk_surf_find_color_by_va(&g_dk.surf, b->zeta_va);
                if (col_as_z && col_as_z->drawn_seq > zs->cload_seq) {
                    color_to_depth_pass(col_as_z, zs);
                    zs->cload_seq = col_as_z->drawn_seq;
                }
            }
            zv = &zs->depth_view;
        }
    }

    /* Resolve textures (render targets, movie upscale, zconv, or guest cache). */
    for (i = 0; i < 4; i++) {
        uint32_t tbase = (0x1B00u + i * 0x40u) / 4u;
        uint32_t tva = b->tex_va[i];
        tscale[i][0] = 1.0f;
        tscale[i][1] = 1.0f;
        if (!(b->regs[tbase + 3] & 0x40000000u) || !b->regs[tbase] || !tva) {
            tex_h[i] = dkMakeTextureHandle(dk_tex_white_desc(g_dk.tex), dk_tex_default_sampler(g_dk.tex));
            continue;
        }
        {
            DkSurf *rt_c = dk_surf_find_color_by_va(&g_dk.surf, tva);
            DkSurf *rt_d = g_dk.ztex_on ? dk_surf_find_depth_by_va(&g_dk.surf, tva) : NULL;
            if (rt_c) {
                uint32_t tw = 0, th = 0;
                int is_lin = 0;
                if (dk_tex_stage_info(b->regs, (int)i, &tw, &th, &is_lin)) {
                    if (is_lin) {
                        tscale[i][0] = 1.0f / (float)tw;
                        tscale[i][1] = 1.0f / (float)th;
                    }
                    dk_rt_scale(tw, th, rt_c->w, rt_c->h, rt_c->aa_sx, rt_c->aa_sy, tscale[i]);
                }
                if (g_dk.pending_render)
                    emit_barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
                tex_h[i] = dkMakeTextureHandle(rt_c->desc_id, dk_tex_default_sampler(g_dk.tex));
                continue;
            }
            if (rt_d) {
                uint32_t tw = 0, th = 0, zdesc;
                uint32_t tfmt = (b->regs[tbase + 1] >> 8) & 0xFFu;
                int is_lin = 0;
                if (dk_tex_stage_info(b->regs, (int)i, &tw, &th, &is_lin)) {
                    if (is_lin) {
                        tscale[i][0] = 1.0f / (float)tw;
                        tscale[i][1] = 1.0f / (float)th;
                    }
                    dk_rt_scale(tw, th, rt_d->w, rt_d->h, rt_d->aa_sx, rt_d->aa_sy, tscale[i]);
                }
                zdesc = zconv_pass(rt_d, tfmt == 0x3Fu);
                tex_h[i] = dkMakeTextureHandle(zdesc, dk_tex_default_sampler(g_dk.tex));
                continue;
            }
        }
        if (g_dk.movie_hd) {
            uint32_t tfmt = (b->regs[tbase + 1] >> 8) & 0xFFu;
            if (tfmt == 0x12u || tfmt == 0x1Eu) {
                int mv_match = 0;
                pthread_mutex_lock(&g_mv_lock);
                if (g_mv.active && g_mv.va == tva) {
                    g_mv.tex_fmt = tfmt;
                    mv_match = 1;
                }
                pthread_mutex_unlock(&g_mv_lock);
                if (mv_match) {
                    uint32_t odesc = 0, mw = 0, mh = 0;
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
        }
        tex_h[i] = dk_tex_bind_stage(g_dk.tex, g_dk.cb, &g_dk.upload, b->regs, (int)i,
                                     tva, b->pal_va[i], g_dk.frame_id,
                                     g_dk.mips_on, g_dk.aniso, g_dk.lod_bias, tscale[i]);
    }

    /* Look up precompiled DKSH shaders by key. */
    build_psh_key(b->regs, &pk);
    vs_key = (b->xform == 2 && b->vp_program)
           ? dk_game_vs_vp_key(b->vp_program, b->vp_slots, b->vp_start)
           : dk_game_vs_fixed_key();
    fs_key = dk_game_fs_key(&pk, sizeof(pk));

    vs = dk_shader_get(g_dk.sh, vs_key, DK_STAGE_VERTEX);
    fs = dk_shader_get(g_dk.sh, fs_key, DK_STAGE_FRAGMENT);
    if (!vs || !fs) {
        DkProgRec rec;
        memset(&rec, 0, sizeof(rec));
        rec.magic = DK_PROG_REC_MAGIC;
        rec.xform = b->xform == 2 ? 2 : 1;
        rec.pk = pk;
        if (rec.xform == 2 && b->vp_program && b->vp_slots <= 136) {
            rec.vp_start = b->vp_start;
            rec.slots = b->vp_slots;
            memcpy(rec.prog, b->vp_program, (size_t)b->vp_slots * 16u);
        }
        if (!vs) { dk_shader_note_missing(g_dk.sh, vs_key, DK_STAGE_VERTEX, &rec, sizeof(rec)); vs = dk_shader_fallback_vs(g_dk.sh); }
        if (!fs) { dk_shader_note_missing(g_dk.sh, fs_key, DK_STAGE_FRAGMENT, &rec, sizeof(rec)); fs = dk_shader_fallback_fs(g_dk.sh); }
    }
    if (!vs || !fs)
        return;

    /* Stream vertex attributes with interleaved-VBO sharing AND per-slot
     * vtx_epoch dedup (cuts upload bandwidth & memory by ~10x!). */
    memset(attribs, 0, sizeof(attribs));
    memset(bufs, 0, sizeof(bufs));
    memset(buf_ext, 0, sizeof(buf_ext));
    for (a = 0; a < NV2A_RAW_ATTRS; a++) {
        if ((b->attr_direct & (1u << a)) && b->direct[a].ptr != NULL) {
            DkVtxAttribSize dsz;
            DkVtxAttribType dt;
            int bgra = 0;
            uint32_t ab = 0;
            if (dk_conv_vtx_attrib(b->direct[a].type, b->direct[a].size, &dsz, &dt, &bgra, &ab)) {
                uint32_t stride = b->direct[a].stride ? b->direct[a].stride : ab;
                const uint8_t *ptr = b->direct[a].ptr;
                uint32_t bytes = stride * b->vertex_count;
                DkGpuAddr gpu = 0;
                uint32_t off_in_buf = 0;
                int found = 0;

                /* 1. Interleaved share with an attribute already bound in this draw. */
                for (i = 0; i < num_bufs; i++) {
                    if (bufs[i].stride == stride && buf_ext[i].size >= bytes) {
                        /* Recover the host ptr for this buffer via direct[] match. */
                        uint32_t pa;
                        for (pa = 0; pa < a; pa++) {
                            if ((b->attr_direct & (1u << pa)) && attribs[pa].bufferId == i && b->direct[pa].ptr) {
                                ptrdiff_t delta = ptr - (b->direct[pa].ptr - attribs[pa].offset);
                                if (delta >= 0 && (uint32_t)delta + ab <= stride) {
                                    attribs[a].bufferId = i;
                                    attribs[a].offset = (uint32_t)delta;
                                    attribs[a].size = dsz;
                                    attribs[a].type = dt;
                                    attribs[a].isBgra = (uint32_t)bgra;
                                    found = 1;
                                    break;
                                }
                                break;
                            }
                        }
                        if (found) break;
                    }
                }
                if (found)
                    continue;

                /* 2. Per-slot cache keyed by (vtx_epoch, interleaved base, bytes). */
                if (b->vtx_epoch != 0) {
                    uint32_t k;
                    for (k = 0; k < g_dk.vcache_used; k++) {
                        if (g_dk.vcache[k].epoch == b->vtx_epoch &&
                            g_dk.vcache[k].stride == stride &&
                            g_dk.vcache[k].bytes >= bytes) {
                            ptrdiff_t d = ptr - g_dk.vcache[k].ptr;
                            if (d >= 0 && (uint32_t)d + ab <= stride) {
                                gpu = g_dk.vcache[k].gpu;
                                off_in_buf = (uint32_t)d;
                                bytes = g_dk.vcache[k].bytes;
                                found = 1;
                                break;
                            }
                        }
                    }
                }

                if (!found) {
                    void *dst = dk_upload_alloc(&g_dk.upload, bytes, 16, &gpu);
                    if (!dst) {
                        g_dk.stat_up_drops++;
                        if (g_dk.stat_up_drops <= 5u)
                            fprintf(stderr, "  [DK] upload ring full (%u/%u KiB) on draw v=%u stride=%u\n",
                                    g_dk.upload.off >> 10, g_dk.upload.slot_size >> 10, b->vertex_count, stride);
                        return;
                    }
                    memcpy(dst, ptr, bytes);
                    if (b->vtx_epoch != 0 && g_dk.vcache_used < 512u) {
                        uint32_t k = g_dk.vcache_used++;
                        g_dk.vcache[k].epoch = b->vtx_epoch;
                        g_dk.vcache[k].ptr = ptr;
                        g_dk.vcache[k].stride = stride;
                        g_dk.vcache[k].bytes = bytes;
                        g_dk.vcache[k].gpu = gpu;
                    }
                }
                attribs[a].bufferId = num_bufs;
                attribs[a].offset = off_in_buf;
                attribs[a].size = dsz;
                attribs[a].type = dt;
                attribs[a].isBgra = (uint32_t)bgra;
                bufs[num_bufs].stride = stride;
                buf_ext[num_bufs].addr = gpu;
                buf_ext[num_bufs].size = bytes;
                num_bufs++;
                continue;
            }
        }
        /* Converted float4 (present) or stride=0 single constant (absent). */
        if ((b->attr_present & (1u << a)) && b->attrs) {
            uint32_t bytes = b->vertex_count * 16u;
            DkGpuAddr gpu = 0;
            float *dst = (float *)dk_upload_alloc(&g_dk.upload, bytes, 16, &gpu);
            if (!dst) {
                g_dk.stat_up_drops++;
                if (g_dk.stat_up_drops <= 5u)
                    fprintf(stderr, "  [DK] upload ring full (%u/%u KiB) on draw v=%u\n",
                            g_dk.upload.off >> 10, g_dk.upload.slot_size >> 10, b->vertex_count);
                return;
            }
            for (i = 0; i < b->vertex_count; i++)
                memcpy(dst + i * 4, b->attrs + (i * NV2A_RAW_ATTRS + a) * 4, 16);
            attribs[a].bufferId = num_bufs;
            attribs[a].offset = 0;
            attribs[a].size = DkVtxAttribSize_4x32;
            attribs[a].type = DkVtxAttribType_Float;
            bufs[num_bufs].stride = 16u;
            buf_ext[num_bufs].addr = gpu;
            buf_ext[num_bufs].size = bytes;
            num_bufs++;
        } else {
            /* Absent attribute: upload 16 bytes once with stride=0 (HW broadcast). */
            DkGpuAddr gpu = 0;
            float *dst = (float *)dk_upload_alloc(&g_dk.upload, 16u, 16, &gpu);
            if (!dst) {
                g_dk.stat_up_drops++;
                return;
            }
            memcpy(dst, b->attr_const[a], 16u);
            attribs[a].bufferId = num_bufs;
            attribs[a].offset = 0;
            attribs[a].size = DkVtxAttribSize_4x32;
            attribs[a].type = DkVtxAttribType_Float;
            bufs[num_bufs].stride = 0u;
            buf_ext[num_bufs].addr = gpu;
            buf_ext[num_bufs].size = 16u;
            num_bufs++;
        }
    }

    if (b->index_count && b->indices) {
        uint32_t ibytes = b->index_count * 4u;
        void *idst = dk_upload_alloc(&g_dk.upload, ibytes, 16, &idx_gpu);
        if (!idst)
            return;
        memcpy(idst, b->indices, ibytes);
    }

    /* Ensure copy-engine uploads, descriptors and new shader code are visible. */
    sync_gpu_caches(0);

    /* Bind render targets & state. */
    cv = &cs->color_view;
    dkCmdBufBindRenderTargets(g_dk.cb, &cv, 1, zv);
    vp.x = 0.0f; vp.y = 0.0f; vp.width = (float)cs->pw; vp.height = (float)cs->ph;
    vp.near = 0.0f; vp.far = 1.0f;
    dk_surface_scissor(b->regs, cs, &sc);
    if (zs && zv) {
        if (sc.x >= zs->alloc_pw) sc.x = 0;
        if (sc.y >= zs->alloc_ph) sc.y = 0;
        if (sc.x + sc.width > zs->alloc_pw) sc.width = zs->alloc_pw - sc.x;
        if (sc.y + sc.height > zs->alloc_ph) sc.height = zs->alloc_ph - sc.y;
    }
    dkCmdBufSetViewports(g_dk.cb, 0, &vp, 1);
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);

    dk_state_from_regs(b->regs, &rast, &ds, &col, &cw, &bl, &sref, &smask, &swmask, bconst, &sgn_eq);
    dkCmdBufBindRasterizerState(g_dk.cb, &rast);
    dkCmdBufBindDepthStencilState(g_dk.cb, &ds);
    dkCmdBufBindColorState(g_dk.cb, &col);
    dkCmdBufBindColorWriteState(g_dk.cb, &cw);
    dkCmdBufBindBlendState(g_dk.cb, 0, &bl);
    dkCmdBufSetBlendConst(g_dk.cb, bconst[0], bconst[1], bconst[2], bconst[3]);
    dkCmdBufSetStencil(g_dk.cb, DkFace_FrontAndBack, swmask, sref, smask);

    shaders[0] = vs;
    shaders[1] = fs;
    dkCmdBufBindShaders(g_dk.cb, DkStageFlag_Vertex | DkStageFlag_Fragment, shaders, 2);

    fill_vs_ubo(b, cs, &vsu);
    push_ubo(g_dk.cb, g_dk.ubo_vs_gpu, sizeof(vsu), &vsu);
    dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Vertex, DK_UBO_VS_FRAME, g_dk.ubo_vs_gpu, sizeof(vsu));

    if (b->xform == 2) {
        if (b->vp_consts && b->vp_const_count > 0) {
            uint32_t nc = b->vp_const_count > 192u ? 192u : b->vp_const_count;
            size_t cbytes = (size_t)nc * 16u;
            if (g_dk.vsc_valid && g_dk.vsc_last_count == nc &&
                memcmp(g_dk.vsc_last, b->vp_consts, cbytes) == 0) {
                g_dk.stat_vsc_hits++;
            } else {
                /* uboSize MUST be sizeof(DkVsConsts) (3072, 256-byte aligned). */
                DkVsConsts vsc;
                memset(&vsc, 0, sizeof(vsc));
                memcpy(vsc.c, b->vp_consts, cbytes);
                push_ubo(g_dk.cb, g_dk.ubo_vsc_gpu, sizeof(vsc), &vsc);
                memcpy(g_dk.vsc_last, b->vp_consts, cbytes);
                g_dk.vsc_last_count = nc;
                g_dk.vsc_valid = 1;
                g_dk.stat_vsc_miss++;
            }
        }
        dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Vertex, DK_UBO_VS_CONSTS,
                                  g_dk.ubo_vsc_gpu, sizeof(DkVsConsts));
    }

    dkCmdBufBindTextures(g_dk.cb, DkStage_Fragment, 0, tex_h, 4);
    dkCmdBufBindVtxAttribState(g_dk.cb, attribs, NV2A_RAW_ATTRS);
    dkCmdBufBindVtxBufferState(g_dk.cb, bufs, num_bufs);
    dkCmdBufBindVtxBuffers(g_dk.cb, 0, buf_ext, num_bufs);

    /* Signed-blend two-pass (MC3 headlight cones: 0xF005 / 0xF006). */
    if (sgn_eq && g_dk.sgn_on) {
        int pass;
        for (pass = 1; pass <= 2; pass++) {
            DkBlendOp op = ((sgn_eq == 0xF005u) == (pass == 1)) ? DkBlendOp_Add : DkBlendOp_RevSub;
            dkBlendStateSetOps(&bl, op, op);
            dkBlendStateSetFactors(&bl, DkBlendFactor_One, DkBlendFactor_One,
                                   DkBlendFactor_One, DkBlendFactor_One);
            dkCmdBufBindBlendState(g_dk.cb, 0, &bl);
            fill_fs_ubo(b->regs, tscale, pass, &fsu);
            push_ubo(g_dk.cb, g_dk.ubo_fs_gpu, sizeof(fsu), &fsu);
            dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Fragment, DK_UBO_FS_FRAME,
                                      g_dk.ubo_fs_gpu, sizeof(fsu));
            if (b->index_count && idx_gpu) {
                dkCmdBufBindIdxBuffer(g_dk.cb, DkIdxFormat_Uint32, idx_gpu);
                dkCmdBufDrawIndexed(g_dk.cb, dk_conv_prim(b->prim), b->index_count, 1, 0, 0, 0);
            } else {
                dkCmdBufDraw(g_dk.cb, dk_conv_prim(b->prim), b->vertex_count, 1, 0, 0);
            }
        }
        g_dk.stat_sgn_draws++;
    } else {
        fill_fs_ubo(b->regs, tscale, 0, &fsu);
        push_ubo(g_dk.cb, g_dk.ubo_fs_gpu, sizeof(fsu), &fsu);
        dkCmdBufBindUniformBuffer(g_dk.cb, DkStage_Fragment, DK_UBO_FS_FRAME,
                                  g_dk.ubo_fs_gpu, sizeof(fsu));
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
    g_dk.pending_render = 1;
    if (cs->w >= 640u && cs->h >= 400u)
        g_dk.last_surf = cs;
    g_dk.stat_draws++;
}

static void dk_blit(const Nv2aBlit *b)
{
    DkSurf *src, *dst;
    DkImageRect sr, dr;
    float sx, sy;

    if (!b || !b->w || !b->h || !dk_init())
        return;
    src = dk_surf_find_by_va(&g_dk.surf, b->src_va);
    dst = dk_surf_find_by_va(&g_dk.surf, b->dst_va);
    if (!src || !dst || src->is_depth || dst->is_depth)
        return;
    cmdbuf_begin_frame();
    sx = (float)src->pw / (float)src->w;
    sy = (float)src->ph / (float)src->h;
    sr.x = (uint32_t)((float)b->sx * sx);
    sr.y = (uint32_t)((float)b->sy * sy);
    sr.z = 0;
    sr.width = (uint32_t)((float)b->w * sx);
    sr.height = (uint32_t)((float)b->h * sy);
    sr.depth = 1;
    dr.x = (uint32_t)((float)b->dx * sx);
    dr.y = (uint32_t)((float)b->dy * sy);
    dr.z = 0;
    dr.width = sr.width;
    dr.height = sr.height;
    dr.depth = 1;
    if (sr.x >= src->pw || sr.y >= src->ph || dr.x >= dst->pw || dr.y >= dst->ph)
        return;
    if (sr.width > src->pw - sr.x)  sr.width = src->pw - sr.x;
    if (sr.height > src->ph - sr.y) sr.height = src->ph - sr.y;
    if (dr.width > dst->pw - dr.x)  dr.width = dst->pw - dr.x;
    if (dr.height > dst->ph - dr.y) dr.height = dst->ph - dr.y;
    if (dr.width < sr.width)   sr.width = dr.width;
    if (dr.height < sr.height) sr.height = dr.height;
    dr.width = sr.width;
    dr.height = sr.height;
    if (!sr.width || !sr.height)
        return;
    /* Copy/2D engines run beside 3D: flush tiled cache + Full barrier first. */
    if (g_dk.pending_render || g_dk.pending_transfer)
        emit_barrier(DkBarrier_Full, DkInvalidateFlags_Image);
    dkCmdBufCopyImage(g_dk.cb, &src->color_view, &sr, &dst->color_view, &dr, 0);
    g_dk.pending_transfer = 1;
    dst->drawn_seq = ++g_dk.surf.seq;
    g_dk.stat_blits++;
}

static void dk_flip(void)
{
    int img_slot = 0;
    DkFence acq_fence;
    const DkImageView *fbv;
    const DkShader *fxaa_fs, *ph_fs;
    DkViewport vp;
    DkScissor sc;

    if (!dk_init())
        return;
    cmdbuf_begin_frame();

    /* Update GPU movie upscale surface if a fresh Bink frame arrived. */
    if (g_dk.movie_hd)
        movie_gpu_update(g_mv.tex_fmt ? g_mv.tex_fmt : 0x1Eu);

    /* Acquire NWindow swapchain image and wait for its acquire fence on GPU. */
    dkSwapchainAcquireImage(g_dk.swapchain, &img_slot, &acq_fence);
    if (img_slot < 0 || (uint32_t)img_slot >= DK_FRAMES)
        return;
    if (dk_check_queue("acquire fence"))
        dkQueueWaitFence(g_dk.queue, &acq_fence);
    fbv = &g_dk.fb_views[img_slot];

    sync_gpu_caches(g_dk.pending_transfer);
    if (g_dk.pending_render)
        emit_barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);
    dkCmdBufBindRenderTargets(g_dk.cb, &fbv, 1, NULL);
    sc.x = 0; sc.y = 0; sc.width = DK_FB_W; sc.height = DK_FB_H;
    dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);
    dkCmdBufClearColorFloat(g_dk.cb, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);

    if (g_dk.last_surf && (fxaa_fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_PRESENT_FXAA, DK_STAGE_FRAGMENT)) != NULL) {
        DkSurf *s = g_dk.last_surf;
        int rect[4];
        DkFixedUniforms u;
        DkResHandle hs[2];
        int do_fill = g_dk.fill_on && g_dk.fill_hold <= 0 && s->vw > 640u && s->vh >= 400u;
        float u0 = 0.0f, u1 = 1.0f, v0 = 0.0f, v1 = 1.0f;
        /* OriginUpperLeft matches NWindow (transform=0) with bit3=0; RECOMP_DK_FLIP_Y=1 flips. */
        uint32_t flags = (do_fill ? 1u : 0u) | (g_dk.steady_on ? 2u : 0u) | (g_dk.fxaa_on ? 4u : 0u) | (g_dk.flip_y ? 8u : 0u);

        nv2a_present_rect((float)s->vw, (float)s->vh, (int)DK_FB_W, (int)DK_FB_H, rect);
        if (rect[0] < 0) rect[0] = 0;
        if (rect[1] < 0) rect[1] = 0;
        if (rect[2] < 1) rect[2] = (int)DK_FB_W;
        if (rect[3] < 1) rect[3] = (int)DK_FB_H;
        if ((uint32_t)rect[0] + (uint32_t)rect[2] > DK_FB_W) rect[2] = (int)(DK_FB_W - (uint32_t)rect[0]);
        if ((uint32_t)rect[1] + (uint32_t)rect[3] > DK_FB_H) rect[3] = (int)(DK_FB_H - (uint32_t)rect[1]);

        if (do_fill && g_dk.steady_on && !g_dk.fill_freeze) {
            const DkShader *fs_st = dk_shader_fixed(g_dk.sh, DK_SH_FS_FILL_STEADY, DK_STAGE_FRAGMENT);
            if (fs_st) {
                int nxt = 1 - g_dk.steady_cur;
                const DkImageView *stv = &g_dk.steady_view[nxt];
                DkFixedUniforms su;
                DkResHandle shs[2];
                memset(&su, 0, sizeof(su));
                su.p0[0] = u0; su.p0[1] = u1; su.p0[2] = v0; su.p0[3] = v1;
                su.p1[0] = 0.025f; su.p1[1] = 0.975f; su.p1[2] = 0.05f;
                shs[0] = dkMakeTextureHandle(s->desc_id, dk_tex_default_sampler(g_dk.tex));
                shs[1] = dkMakeTextureHandle(g_dk.steady_desc[g_dk.steady_cur], dk_tex_default_sampler(g_dk.tex));
                dkCmdBufBindRenderTargets(g_dk.cb, &stv, 1, NULL);
                draw_fullscreen_pass(fs_st, 1, 1, &su, shs, 2);
                dkCmdBufBarrier(g_dk.cb, DkBarrier_Fragments, DkInvalidateFlags_Image);
                g_dk.steady_cur = nxt;
                dkCmdBufBindRenderTargets(g_dk.cb, &fbv, 1, NULL);
            }
        }

        memset(&u, 0, sizeof(u));
        u.p0[0] = 1.0f / (float)s->pw;
        u.p0[1] = 1.0f / (float)s->ph;
        u.p0[2] = 1.0f - 0.5f / (float)s->pw;
        u.p0[3] = 1.0f - 0.5f / (float)s->ph;
        u.p1[0] = u0; u.p1[1] = u1; u.p1[2] = v0; u.p1[3] = v1;
        /* 4:3 middle crop inside 720x480 */
        u.p2[0] = 40.0f / 720.0f; u.p2[1] = 680.0f / 720.0f;
        u.p2[2] = 60.0f / 480.0f; u.p2[3] = 420.0f / 480.0f;
        u.p3[0] = 0.025f; u.p3[1] = 0.975f;
        /* AMD CAS negative lobe magnitude: 1 / mix(8, 5, k) (matching nv2a_gl.c:6196). */
        u.p3[2] = g_dk.sharpen > 0.0f ? (1.0f / (8.0f + (5.0f - 8.0f) * g_dk.sharpen)) : 0.0f;
        u.p3[3] = (float)flags;

        vp.x = (float)rect[0]; vp.y = (float)rect[1];
        vp.width = (float)rect[2]; vp.height = (float)rect[3];
        vp.near = 0.0f; vp.far = 1.0f;
        sc.x = (uint32_t)rect[0]; sc.y = (uint32_t)rect[1];
        sc.width = (uint32_t)rect[2]; sc.height = (uint32_t)rect[3];
        dkCmdBufSetViewports(g_dk.cb, 0, &vp, 1);
        dkCmdBufSetScissors(g_dk.cb, 0, &sc, 1);

        hs[0] = dkMakeTextureHandle(s->desc_id, dk_tex_default_sampler(g_dk.tex));
        hs[1] = dkMakeTextureHandle(g_dk.steady_on ? g_dk.steady_desc[g_dk.steady_cur] : dk_tex_white_desc(g_dk.tex),
                                    dk_tex_default_sampler(g_dk.tex));
        draw_fullscreen_rect(fxaa_fs, rect[0], rect[1], (uint32_t)rect[2], (uint32_t)rect[3], &u, hs, 2);
    } else if ((ph_fs = dk_shader_fixed(g_dk.sh, DK_SH_FS_PLACEHOLDER, DK_STAGE_FRAGMENT)) != NULL) {
        DkFixedUniforms u;
        memset(&u, 0, sizeof(u));
        u.p0[0] = 0.05f; u.p0[1] = 0.05f; u.p0[2] = 0.08f; u.p0[3] = 1.0f;
        draw_fullscreen_pass(ph_fs, DK_FB_W, DK_FB_H, &u, NULL, 0);
    }

    if (g_dk.cmd_used[g_dk.slot] > g_dk.stat_cmd_peak)
        g_dk.stat_cmd_peak = g_dk.cmd_used[g_dk.slot];
    cmdbuf_submit_flush(1);
    if (dk_check_queue("present"))
        dkQueuePresentImage(g_dk.queue, g_dk.swapchain, img_slot);

    saltynx_heartbeat(DK_FB_W, DK_FB_H);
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
            saltynx_update(fps, sum / (double)snx_hist_n, DK_FB_W, DK_FB_H, (uint64_t)g_dk.frame_id);
            snx_last_tick = now;
            snx_last_frame = g_dk.frame_id;
        }
    }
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
    NV2A_BACKEND_RAW_DIRECT,
    dk_prepare,
    dk_blit,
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
    static uint32_t last_frames;
    uint32_t cur_frames = __atomic_load_n(&g_dk.stat_frames, __ATOMIC_RELAXED);
    uint32_t dframes = cur_frames - last_frames;
    uint32_t loaded = 0, total = 0, miss = 0, cused = 0, ccap = 0;
    last_frames = cur_frames;
    if (!out || n == 0)
        return;
    dk_shader_stats(g_dk.sh, &loaded, &total, &miss, &cused, &ccap);
    snprintf(out, n,
             "DK %.1f/s draws=%u clears=%u blits=%u sgn=%u cz=%u zconv=%u up=%uK/%uK drop=%u cmd=%uK/%uK vsc=%u/%u pool=%uK/%uK(f%uK) sh=%u/%u miss=%u code=%uK/%uK",
             secs > 0.0 ? (double)dframes / secs : 0.0,
             g_dk.stat_draws, g_dk.stat_clears, g_dk.stat_blits,
             g_dk.stat_sgn_draws, g_dk.stat_cz_loads, g_dk.stat_zconv,
             g_dk.stat_up_peak >> 10, g_dk.upload.slot_size >> 10, g_dk.stat_up_drops,
             g_dk.stat_cmd_peak >> 10, (DK_CMD_MEM_SZ / DK_FRAMES) >> 10,
             g_dk.stat_vsc_hits, g_dk.stat_vsc_miss,
             g_dk.img_pool.off >> 10, g_dk.img_pool.size >> 10, g_dk.img_pool.free_bytes >> 10,
             loaded, total, miss, cused >> 10, ccap >> 10);
    g_dk.stat_draws = 0;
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
