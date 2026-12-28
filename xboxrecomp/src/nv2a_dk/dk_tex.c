/*
 * dk_tex.c -- Deko3D texture cache, descriptor pool, sampler cache & DXT upload.
 *
 * Uses nv2a_backend_decode_texture() for swizzled/linear/paletted formats and
 * uploads BC1/BC2/BC3 (DXT1/3/5) directly when dimensions are block-aligned.
 * Integrates with hd_pack.h for optional background-loaded HD replacements.
 */
#include "dk_tex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dk_pack.h"
#include "dk_state.h"
#include "hd_pack.h"
#include "nv2a_backend.h"

extern ptrdiff_t g_xbox_mem_offset;

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

/* ── GPU Image Pool ────────────────────────────────────────────────── */

void dk_fix_tile_size(DkImageLayoutMaker *m, uint32_t rows)
{
    uint32_t gobs, tile, shrunk;
    if (m->flags & (DkImageFlags_PitchLinear | DkImageFlags_CustomTileSize | DkImageFlags_UsageVideo))
        return;
    if (m->type == DkImageType_1D || m->type == DkImageType_1DArray ||
        m->type == DkImageType_3D || m->type == DkImageType_Buffer)
        return;
    if ((m->type == DkImageType_2DMS || m->type == DkImageType_2DMSArray) &&
        (m->msMode == DkMsMode_4x || m->msMode == DkMsMode_8x))
        rows *= 2u;
    gobs = (rows + rows / 2u + 7u) / 8u;
    tile = gobs >= 16u ? 4u : gobs >= 8u ? 3u : gobs >= 4u ? 2u : gobs >= 2u ? 1u : 0u;
    shrunk = tile;
    while (shrunk > 0u && (8u << (shrunk - 1u)) >= rows)
        shrunk--;
    if (shrunk != tile) {
        m->flags |= DkImageFlags_CustomTileSize;
        m->tileSize = (DkTileSize)shrunk;
    }
}

int dk_img_pool_init(DkImgPool *p, DkDevice dev, uint32_t size)
{
    DkMemBlockMaker m;
    memset(p, 0, sizeof(*p));
    p->dev = dev;
    p->size = align_up(size, DK_MEMBLOCK_ALIGNMENT);
    fprintf(stderr, "  [DK] alloc image pool: %u KiB\n", p->size >> 10);
    fflush(stderr);
    dkMemBlockMakerDefaults(&m, dev, p->size);
    m.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    p->mem = dkMemBlockCreate(&m);
    if (!p->mem) {
        fprintf(stderr, "  [DK] failed to allocate image pool (%u MiB)\n", p->size >> 20);
        return 0;
    }
    return 1;
}

void dk_img_pool_destroy(DkImgPool *p)
{
    if (p && p->mem) {
        dkMemBlockDestroy(p->mem);
        p->mem = NULL;
    }
}

uint32_t dk_img_pool_alloc(DkImgPool *p, uint32_t sz, uint32_t align)
{
    uint32_t i, best = UINT32_MAX, best_pad = 0, best_waste = UINT32_MAX;
    uint32_t off;
    if (!p || !p->mem || sz == 0)
        return UINT32_MAX;
    if (align < 1u) align = 1u;

    /* First search coalesced free list (best-fit) to avoid OOM during texture churn. */
    for (i = 0; i < p->free_count; i++) {
        uint32_t start = align_up(p->free_list[i].off, align);
        uint32_t pad = start - p->free_list[i].off;
        if (pad <= p->free_list[i].size && p->free_list[i].size - pad >= sz) {
            uint32_t waste = p->free_list[i].size - pad - sz;
            if (waste < best_waste) {
                best = i;
                best_pad = pad;
                best_waste = waste;
                if (waste == 0 && pad == 0)
                    break;
            }
        }
    }
    if (best != UINT32_MAX) {
        uint32_t blk_off = p->free_list[best].off;
        uint32_t blk_sz = p->free_list[best].size;
        uint32_t ret = blk_off + best_pad;
        uint32_t tail_off = ret + sz;
        uint32_t tail_sz = (blk_off + blk_sz) - tail_off;
        if (best_pad > 0 && tail_sz > 0 && p->free_count < DK_IMG_MAX_FREE) {
            p->free_list[best].size = best_pad;
            p->free_list[p->free_count].off = tail_off;
            p->free_list[p->free_count].size = tail_sz;
            p->free_count++;
        } else if (best_pad > 0) {
            p->free_list[best].size = best_pad;
        } else if (tail_sz > 0) {
            p->free_list[best].off = tail_off;
            p->free_list[best].size = tail_sz;
        } else {
            p->free_list[best] = p->free_list[--p->free_count];
        }
        p->free_bytes -= sz;
        return ret;
    }

    off = align_up(p->off, align);
    if (off > p->size || sz > p->size - off)
        return UINT32_MAX;
    p->off = off + sz;
    return off;
}

void dk_img_pool_free(DkImgPool *p, uint32_t off, uint32_t sz)
{
    uint32_t i;
    if (!p || sz == 0 || off >= p->size)
        return;
    if (sz > p->size - off)
        sz = p->size - off;

    /* Shrink high-water mark immediately if at the top. */
    if (off + sz == p->off) {
        p->off = off;
        for (;;) {
            int merged = 0;
            for (i = 0; i < p->free_count; i++) {
                if (p->free_list[i].off + p->free_list[i].size == p->off) {
                    p->off = p->free_list[i].off;
                    p->free_bytes -= p->free_list[i].size;
                    p->free_list[i] = p->free_list[--p->free_count];
                    merged = 1;
                    break;
                }
            }
            if (!merged)
                break;
        }
        return;
    }

    /* Coalesce with any adjacent free block. */
    for (i = 0; i < p->free_count; i++) {
        DkImgFreeBlk *b = &p->free_list[i];
        if (b->off + b->size == off) {
            b->size += sz;
            p->free_bytes += sz;
            return;
        }
        if (off + sz == b->off) {
            b->off = off;
            b->size += sz;
            p->free_bytes += sz;
            return;
        }
    }
    if (p->free_count < DK_IMG_MAX_FREE) {
        p->free_list[p->free_count].off = off;
        p->free_list[p->free_count].size = sz;
        p->free_count++;
        p->free_bytes += sz;
    }
}

void dk_img_pool_defer_free(DkImgPool *p, uint32_t off, uint32_t sz)
{
    uint32_t s;
    if (!p || sz == 0)
        return;
    s = p->cur_slot % DK_IMG_DEFER_SLOTS;
    if (p->defer_count[s] < DK_IMG_DEFER_MAX) {
        DkImgFreeBlk *b = &p->defer_list[s][p->defer_count[s]++];
        b->off = off;
        b->size = sz;
    }
}

void dk_img_pool_drain_slot(DkImgPool *p, uint32_t slot)
{
    uint32_t s, i;
    if (!p)
        return;
    s = slot % DK_IMG_DEFER_SLOTS;
    p->cur_slot = s;
    for (i = 0; i < p->defer_count[s]; i++)
        dk_img_pool_free(p, p->defer_list[s][i].off, p->defer_list[s][i].size);
    p->defer_count[s] = 0;
}

void dk_img_pool_reset(DkImgPool *p)
{
    if (p) {
        p->off = 0;
        p->free_count = 0;
        p->free_bytes = 0;
        memset(p->defer_count, 0, sizeof(p->defer_count));
    }
}

/* ── Upload Ring ───────────────────────────────────────────────────── */

int dk_upload_init(DkUploadRing *r, DkDevice dev, uint32_t total_size, uint32_t slots)
{
    DkMemBlockMaker m;
    memset(r, 0, sizeof(*r));
    r->size = align_up(total_size, DK_MEMBLOCK_ALIGNMENT);
    dkMemBlockMakerDefaults(&m, dev, r->size);
    m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    r->mem = dkMemBlockCreate(&m);
    if (!r->mem) {
        fprintf(stderr, "  [DK] failed to allocate upload ring (%u MiB)\n", r->size >> 20);
        return 0;
    }
    r->cpu = (uint8_t *)dkMemBlockGetCpuAddr(r->mem);
    r->gpu = dkMemBlockGetGpuAddr(r->mem);
    r->slot_size = slots ? (r->size / slots) & ~(DK_UNIFORM_BUF_ALIGNMENT - 1u) : r->size;
    r->slot_base = 0;
    r->off = 0;
    return 1;
}

void dk_upload_destroy(DkUploadRing *r)
{
    if (r && r->mem) {
        dkMemBlockDestroy(r->mem);
        r->mem = NULL;
    }
}

void dk_upload_begin_slot(DkUploadRing *r, uint32_t slot)
{
    r->slot_base = slot * r->slot_size;
    r->off = 0;
}

void *dk_upload_alloc(DkUploadRing *r, uint32_t size, uint32_t align, DkGpuAddr *out_gpu)
{
    uint32_t off;
    if (!r || !r->cpu || size == 0)
        return NULL;
    if (align < 16u) align = 16u;
    off = align_up(r->off, align);
    if (off + size > r->slot_size)
        return NULL;
    r->off = off + size;
    if (out_gpu)
        *out_gpu = r->gpu + r->slot_base + off;
    return r->cpu + r->slot_base + off;
}

/* ── Sampler Cache ─────────────────────────────────────────────────── */

typedef struct {
    DkSampler key;
    uint32_t  id;
} DkSampSlot;

#define DK_TEX_SLOTS 1536u

struct DkTexCache {
    DkDevice           dev;
    DkImgPool         *img_pool;
    DkMemBlock         desc_mem;
    DkGpuAddr          img_desc_gpu;
    DkGpuAddr          samp_desc_gpu;
    DkImageDescriptor *img_descs;
    DkSamplerDescriptor *samp_descs;
    uint32_t           img_desc_used;
    uint32_t           samp_desc_used;

    DkSampSlot         samps[DK_MAX_SAMP_DESCS];
    DkTexEntry         entries[DK_TEX_SLOTS];
    uint32_t           entry_count;

    DkImage            white_img;
    DkImageView        white_view;
    uint32_t           white_desc;
    uint32_t           default_samp;
    int                white_uploaded;
    int                descs_dirty;
    int                transfers_dirty;
};

int dk_tex_take_descs_dirty(DkTexCache *tc)
{
    int d;
    if (!tc)
        return 0;
    d = tc->descs_dirty;
    tc->descs_dirty = 0;
    return d;
}

int dk_tex_take_transfers_dirty(DkTexCache *tc)
{
    int d;
    if (!tc)
        return 0;
    d = tc->transfers_dirty;
    tc->transfers_dirty = 0;
    return d;
}

int dk_tex_cache_init(DkTexCache **out, DkDevice dev, DkImgPool *img_pool,
                      DkMemBlock desc_mem, uint32_t img_desc_off, uint32_t samp_desc_off)
{
    DkTexCache *tc;
    uint8_t *cpu = (uint8_t *)dkMemBlockGetCpuAddr(desc_mem);
    DkGpuAddr gpu = dkMemBlockGetGpuAddr(desc_mem);
    DkImageLayoutMaker lm;
    DkImageLayout layout;
    uint32_t off;

    *out = NULL;
    tc = (DkTexCache *)calloc(1, sizeof(*tc));
    if (!tc)
        return 0;
    tc->dev = dev;
    tc->img_pool = img_pool;
    tc->desc_mem = desc_mem;
    tc->img_descs = (DkImageDescriptor *)(cpu + img_desc_off);
    tc->img_desc_gpu = gpu + img_desc_off;
    tc->samp_descs = (DkSamplerDescriptor *)(cpu + samp_desc_off);
    tc->samp_desc_gpu = gpu + samp_desc_off;

    /* Create 1x1 white fallback texture. */
    dkImageLayoutMakerDefaults(&lm, dev);
    lm.type = DkImageType_2D;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = 1;
    lm.dimensions[1] = 1;
    lm.mipLevels = 1;
    dkImageLayoutInitialize(&layout, &lm);
    off = dk_img_pool_alloc(img_pool, (uint32_t)dkImageLayoutGetSize(&layout),
                            dkImageLayoutGetAlignment(&layout));
    if (off == UINT32_MAX) {
        free(tc);
        return 0;
    }
    dkImageInitialize(&tc->white_img, &layout, img_pool->mem, off);
    dkImageViewDefaults(&tc->white_view, &tc->white_img);
    tc->white_desc = dk_tex_alloc_desc(tc);
    dk_tex_write_img_desc(tc, tc->white_desc, &tc->white_view);
    tc->default_samp = dk_tex_get_sampler(tc, DkFilter_Linear, DkFilter_Linear,
                                          DkMipFilter_None,
                                          DkWrapMode_ClampToEdge, DkWrapMode_ClampToEdge,
                                          1.0f, 0.0f);
    *out = tc;
    return 1;
}

void dk_tex_cache_destroy(DkTexCache *tc)
{
    free(tc);
}

void dk_tex_bind_sets(DkTexCache *tc, DkCmdBuf cb)
{
    dkCmdBufBindImageDescriptorSet(cb, tc->img_desc_gpu, DK_MAX_IMG_DESCS);
    dkCmdBufBindSamplerDescriptorSet(cb, tc->samp_desc_gpu, DK_MAX_SAMP_DESCS);
}

uint32_t dk_tex_alloc_desc(DkTexCache *tc)
{
    if (tc->img_desc_used >= DK_MAX_IMG_DESCS)
        return 0;
    return tc->img_desc_used++;
}

void dk_tex_write_img_desc(DkTexCache *tc, uint32_t desc_id, const DkImageView *view)
{
    if (desc_id >= DK_MAX_IMG_DESCS)
        return;
    dkImageDescriptorInitialize(&tc->img_descs[desc_id], view, false, false);
    tc->descs_dirty = 1;
}

uint32_t dk_tex_get_sampler(DkTexCache *tc, DkFilter min_f, DkFilter mag_f,
                            DkMipFilter mip_f, DkWrapMode wu, DkWrapMode wv,
                            float max_aniso, float lod_bias)
{
    DkSampler s;
    uint32_t i;

    dkSamplerDefaults(&s);
    s.minFilter = min_f;
    s.magFilter = mag_f;
    s.mipFilter = mip_f;
    s.wrapMode[0] = wu;
    s.wrapMode[1] = wv;
    s.wrapMode[2] = DkWrapMode_ClampToEdge;
    s.maxAnisotropy = max_aniso < 1.0f ? 1.0f : (max_aniso > 16.0f ? 16.0f : max_aniso);
    s.lodBias = lod_bias;

    for (i = 0; i < tc->samp_desc_used; i++) {
        if (memcmp(&tc->samps[i].key, &s, sizeof(s)) == 0)
            return tc->samps[i].id;
    }
    if (tc->samp_desc_used >= DK_MAX_SAMP_DESCS)
        return 0;
    i = tc->samp_desc_used++;
    tc->samps[i].key = s;
    tc->samps[i].id = i;
    dkSamplerDescriptorInitialize(&tc->samp_descs[i], &s);
    tc->descs_dirty = 1;
    return i;
}

uint32_t dk_tex_white_desc(DkTexCache *tc) { return tc->white_desc; }
uint32_t dk_tex_default_sampler(DkTexCache *tc) { return tc->default_samp; }

int dk_tex_upload_rgba(DkCmdBuf cb, DkUploadRing *up, const DkImageView *dst,
                       const void *pixels, uint32_t w, uint32_t h, uint32_t row_bytes)
{
    uint32_t total = row_bytes * h;
    DkGpuAddr gpu = 0;
    void *mem = dk_upload_alloc(up, total, 128, &gpu);
    /* deko3d DkCopyBuf::rowLength is in BYTES (0 = tightly packed). */
    DkCopyBuf src = { gpu, (row_bytes == w * 4u) ? 0u : row_bytes, 0u };
    DkImageRect rect = { 0, 0, 0, w, h, 1 };
    if (!mem || !pixels || !w || !h)
        return 0;
    memcpy(mem, pixels, total);
    dkCmdBufCopyBufferToImage(cb, &src, dst, &rect, 0);
    return 1;
}

int dk_tex_upload_r8(DkCmdBuf cb, DkUploadRing *up, const DkImageView *dst,
                     const void *pixels, uint32_t w, uint32_t h, uint32_t stride)
{
    uint32_t row = (w + 31u) & ~31u;
    uint32_t total = row * h;
    DkGpuAddr gpu = 0;
    uint8_t *mem = (uint8_t *)dk_upload_alloc(up, total, 128, &gpu);
    /* deko3d DkCopyBuf::rowLength is in BYTES (0 = tightly packed). */
    DkCopyBuf src = { gpu, (row == w) ? 0u : row, 0u };
    DkImageRect rect = { 0, 0, 0, w, h, 1 };
    uint32_t y;
    if (!mem || !pixels || !w || !h)
        return 0;
    if (stride == 0 || (int32_t)stride < 0)
        return 0;
    for (y = 0; y < h; y++)
        memcpy(mem + y * row, (const uint8_t *)pixels + y * stride, w);
    dkCmdBufCopyBufferToImage(cb, &src, dst, &rect, 0);
    return 1;
}

void dk_tex_ensure_uploaded(DkTexCache *tc, DkCmdBuf cb, DkUploadRing *up)
{
    static const uint32_t white = 0xFFFFFFFFu;
    if (tc->white_uploaded)
        return;
    if (dk_tex_upload_rgba(cb, up, &tc->white_view, &white, 1, 1, 4)) {
        tc->white_uploaded = 1;
        tc->transfers_dirty = 1;
    }
}

/* Sample a sparse content hash across guest texture bytes so animations and
 * overwritten scratch buffers invalidate cleanly without hashing megabytes. */
static int dk_decode_indexed(uint32_t va, uint32_t pal_va, uint32_t pal_reg,
                             uint32_t w, uint32_t h, uint32_t *out)
{
    const uint8_t *mem;
    const uint8_t *idx;
    uint32_t entries, x, y;
    static uint32_t swz_x[4096], swz_y[4096];
    uint32_t bit = 1u, mx = w - 1u, my = h - 1u;
    uint32_t sh = 0;

    if (!g_xbox_mem_offset || !va || !pal_va || !(pal_reg & ~0x3Fu))
        return 0;
    if (w == 0 || h == 0 || w > 4096 || h > 4096)
        return 0;
    /* Power-of-2 Morton swizzle LUT (matching nv2a_gl.c decode_indexed). */
    for (x = 0; x < w; x++) swz_x[x] = 0;
    for (y = 0; y < h; y++) swz_y[y] = 0;
    while (mx || my) {
        if (mx) {
            for (x = 0; x < w; x++)
                swz_x[x] |= ((x & bit) ? 1u : 0u) << sh;
            sh++;
            mx >>= 1;
        }
        if (my) {
            for (y = 0; y < h; y++)
                swz_y[y] |= ((y & bit) ? 1u : 0u) << sh;
            sh++;
            my >>= 1;
        }
        bit <<= 1;
    }

    mem = (const uint8_t *)g_xbox_mem_offset;
    idx = mem + va;
    entries = 256u >> ((pal_reg >> 2) & 3u);
    for (y = 0; y < h; y++) {
        uint32_t sy = swz_y[y];
        for (x = 0; x < w; x++) {
            uint32_t pi = idx[swz_x[x] | sy];
            uint32_t c;
            if (pi >= entries) pi = 0;
            memcpy(&c, mem + pal_va + pi * 4u, 4);
            out[y * w + x] = c;
        }
    }
    return 1;
}

static uint64_t hash_guest_tex(uint32_t va, uint32_t pal_va, uint32_t w, uint32_t h, uint32_t fmt)
{
    const uint8_t *base;
    uint64_t hash = DK_FNV64_BASIS;
    uint32_t est = w * h;
    uint32_t step, i;

    if (!va || !g_xbox_mem_offset)
        return 0;
    /* DXT formats are 0.5 or 1 byte/pixel; 0x0B/0x00/0x01/0x19 are 1 byte/pixel. */
    if (fmt == 0x0C) est = (w * h) / 2;
    else if (fmt == 0x0E || fmt == 0x0F || fmt == 0x0B || fmt == 0x00 || fmt == 0x01 || fmt == 0x19) est = w * h;
    else est = w * h * 4;
    if (est < 16) est = 16;
    if (est > (4u << 20)) est = (4u << 20);

    base = (const uint8_t *)((uintptr_t)g_xbox_mem_offset + va);
    /* Full hash up to 64 KiB so dynamic font/UI atlases always detect updates. */
    if (est <= 65536u) {
        hash = dk_fnv1a64(hash, base, est);
    } else {
        step = est / 64u;
        for (i = 0; i < 64u; i++)
            hash = dk_fnv1a64(hash, base + i * step, 16);
    }
    if (fmt == 0x0B && pal_va) {
        const uint8_t *pal = (const uint8_t *)((uintptr_t)g_xbox_mem_offset + pal_va);
        hash = dk_fnv1a64(hash, pal, 1024);
    }
    return hash;
}

static int nv_is_dxt(uint32_t fmt, DkImageFormat *out_fmt, uint32_t *out_blk_bytes)
{
    switch (fmt) {
    case 0x0C: *out_fmt = DkImageFormat_RGBA_BC1; *out_blk_bytes = 8;  return 1;
    case 0x0E: *out_fmt = DkImageFormat_RGBA_BC2; *out_blk_bytes = 16; return 1;
    case 0x0F: *out_fmt = DkImageFormat_RGBA_BC3; *out_blk_bytes = 16; return 1;
    default: return 0;
    }
}

static uint32_t nv_tex_dim(uint32_t fmt_reg, int shift, int rect_dim)
{
    if (rect_dim > 0)
        return (uint32_t)rect_dim;
    return 1u << ((fmt_reg >> shift) & 0xFu);
}

static int dk_tex_size_from_format(uint32_t color)
{
    if (color >= 0x0C && color <= 0x0F)
        return 1;
    switch (color) {
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15:
    case 0x16: case 0x17: case 0x18: case 0x1B: case 0x1C: case 0x1D:
    case 0x1E: case 0x1F: case 0x20: case 0x24: case 0x25: case 0x26:
    case 0x2E: case 0x2F: case 0x30: case 0x31: case 0x34: case 0x35:
    case 0x36: case 0x37: case 0x40: case 0x41: case 0x43: case 0x44:
    case 0x45: case 0x46:
        return 0;
    default:
        return 1;
    }
}

int dk_tex_stage_info(const uint32_t *r, int st, uint32_t *out_w, uint32_t *out_h, int *out_is_lin)
{
    uint32_t base = (0x1B00u + (uint32_t)st * 0x40u) / 4u;
    uint32_t fmt_reg = r[base + 1];
    uint32_t rect_reg = r[base + 7];
    uint32_t fmt = (fmt_reg >> 8) & 0xFFu;
    int is_lin = !dk_tex_size_from_format(fmt);
    uint32_t w = is_lin ? (rect_reg >> 16) : nv_tex_dim(fmt_reg, 20, 0);
    uint32_t h = is_lin ? (rect_reg & 0xFFFFu) : nv_tex_dim(fmt_reg, 24, 0);
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    if (out_is_lin) *out_is_lin = is_lin;
    return (w > 0 && h > 0 && w <= 4096 && h <= 4096);
}

DkResHandle dk_tex_bind_stage(DkTexCache *tc, DkCmdBuf cb, DkUploadRing *up,
                              const uint32_t *r, int st,
                              uint32_t tex_va, uint32_t pal_va,
                              uint32_t frame_id,
                              int mips_on, float aniso, float lod_bias,
                              float out_scale[2])
{
    uint32_t base = (0x1B00u + (uint32_t)st * 0x40u) / 4u;
    uint32_t fmt_reg = r[base + 1]; /* SET_TEXTURE_FORMAT */
    uint32_t addr_reg = r[base + 2]; /* SET_TEXTURE_ADDRESS */
    uint32_t ctrl0 = r[base + 3];    /* SET_TEXTURE_CONTROL0 */
    uint32_t pitch_reg = r[base + 4]; /* SET_TEXTURE_CONTROL1 */
    uint32_t filter_reg = r[base + 5]; /* SET_TEXTURE_FILTER */
    uint32_t rect_reg = r[base + 7]; /* SET_TEXTURE_IMAGE_RECT */
    uint32_t fmt = (fmt_reg >> 8) & 0xFFu;
    uint32_t is_cube = (fmt_reg >> 2) & 1u;
    uint32_t is_lin = !dk_tex_size_from_format(fmt);
    uint32_t w, h, levels;
    uint64_t hash;
    uint32_t i;
    DkTexEntry *slot = NULL;
    DkFilter min_f, mag_f;
    DkMipFilter mip_f;
    DkWrapMode wu, wv;
    uint32_t samp_id;

    out_scale[0] = 1.0f;
    out_scale[1] = 1.0f;

    /* Match nv2a_gl.c bind_stage: skip disabled texture stages cleanly. */
    if (!(ctrl0 & 0x40000000u) || !r[base] || !tex_va || !g_xbox_mem_offset)
        return dkMakeTextureHandle(tc->white_desc, tc->default_samp);

    if (is_lin) {
        w = rect_reg >> 16;
        h = rect_reg & 0xFFFFu;
    } else {
        w = nv_tex_dim(fmt_reg, 20, 0);
        h = nv_tex_dim(fmt_reg, 24, 0);
    }
    if (w == 0 || h == 0 || w > 4096 || h > 4096)
        return dkMakeTextureHandle(tc->white_desc, tc->default_samp);

    if (is_lin) {
        out_scale[0] = 1.0f / (float)w;
        out_scale[1] = 1.0f / (float)h;
    }

    levels = (fmt_reg >> 16) & 0xFu;
    if (levels == 0 || !mips_on) levels = 1;

    min_f = ((filter_reg >> 16) & 0xFu) >= 2 ? DkFilter_Linear : DkFilter_Nearest;
    mag_f = ((filter_reg >> 24) & 0xFu) >= 2 ? DkFilter_Linear : DkFilter_Nearest;
    mip_f = (levels > 1) ? DkMipFilter_Linear : DkMipFilter_None;
    wu = dk_conv_wrap(addr_reg & 0xFu);
    wv = dk_conv_wrap((addr_reg >> 8) & 0xFu);
    samp_id = dk_tex_get_sampler(tc, min_f, mag_f, mip_f, wu, wv,
                                 levels > 1 ? aniso : 1.0f,
                                 levels > 1 ? lod_bias : 0.0f);

    hash = hash_guest_tex(tex_va, pal_va, w, h, fmt);

    /* First check for exact cache hit (unchanged contents). */
    for (i = 0; i < tc->entry_count; i++) {
        DkTexEntry *e = &tc->entries[i];
        if (e->has_img && e->va == tex_va && e->w == w && e->h == h && e->fmt == fmt &&
            e->is_cube == is_cube && e->hash == hash) {
            e->last_used = frame_id;
            return dkMakeTextureHandle(e->desc_id, samp_id);
        }
    }

    /* Next reuse an existing entry at the same (va, w, h, fmt, is_cube) so
     * streaming/animated textures (Bink movies, CPU-updated HUD/fonts) NEVER
     * leak GPU image pool memory. */
    for (i = 0; i < tc->entry_count; i++) {
        DkTexEntry *e = &tc->entries[i];
        if (e->has_img && e->va == tex_va && e->w == w && e->h == h && e->fmt == fmt &&
            e->is_cube == is_cube) {
            slot = e;
            break;
        }
    }

    /* Allocate a new cache entry (or evict the oldest unused entry past GPU flight). */
    if (!slot) {
        if (tc->entry_count < DK_TEX_SLOTS) {
            slot = &tc->entries[tc->entry_count++];
            slot->desc_id = dk_tex_alloc_desc(tc);
        } else {
            uint32_t oldest = UINT32_MAX;
            /* Prefer entries not referenced by the last 3 in-flight frames. */
            for (i = 0; i < DK_TEX_SLOTS; i++) {
                if (frame_id - tc->entries[i].last_used >= 4u) {
                    if (oldest == UINT32_MAX || tc->entries[i].last_used < tc->entries[oldest].last_used)
                        oldest = i;
                }
            }
            if (oldest == UINT32_MAX) {
                /* All slots active recently: avoid clobbering a descriptor in-flight. */
                return dkMakeTextureHandle(tc->white_desc, samp_id);
            }
            slot = &tc->entries[oldest];
        }
    }

    {
        DkImageFormat dk_fmt = DkImageFormat_BGRA8_Unorm;
        uint32_t blk_bytes = 0;
        int dxt_ok = !is_cube && nv_is_dxt(fmt, &dk_fmt, &blk_bytes) &&
                     (w >= 4 && h >= 4 && (w % 4) == 0 && (h % 4) == 0);
        DkImageFormat want_fmt = dxt_ok ? dk_fmt : DkImageFormat_BGRA8_Unorm;
        int can_reuse = slot->has_img &&
                        slot->alloc_w == w && slot->alloc_h == h &&
                        slot->alloc_fmt == (uint32_t)want_fmt &&
                        slot->alloc_cube == is_cube;

        if (!can_reuse) {
            DkImageLayoutMaker lm;
            DkImageLayout layout;
            uint32_t off;
            uint32_t need_sz, need_al;

            /* Defer-free previous image memory so in-flight draws remain safe. */
            if (slot->has_img && slot->alloc_bytes > 0) {
                dk_img_pool_defer_free(tc->img_pool, slot->img_off, slot->alloc_bytes);
                slot->alloc_bytes = 0;
            }

            dkImageLayoutMakerDefaults(&lm, tc->dev);
            lm.type = is_cube ? DkImageType_Cubemap : DkImageType_2D;
            lm.format = want_fmt;
            lm.dimensions[0] = w;
            lm.dimensions[1] = h;
            lm.mipLevels = 1; /* single mip upload path for now; mipgen can follow */
            dk_fix_tile_size(&lm, dxt_ok ? ((h + 3u) / 4u) : h);
            dkImageLayoutInitialize(&layout, &lm);
            need_sz = (uint32_t)dkImageLayoutGetSize(&layout);
            need_al = dkImageLayoutGetAlignment(&layout);
            off = dk_img_pool_alloc(tc->img_pool, need_sz, need_al);
            if (off == UINT32_MAX) {
                static int oom_logged;
                if (oom_logged++ < 5)
                    fprintf(stderr, "  [DK] image pool full (%u/%u KiB, free=%uK) for tex 0x%08X %ux%u fmt=0x%02X\n",
                            tc->img_pool->off >> 10, tc->img_pool->size >> 10,
                            tc->img_pool->free_bytes >> 10, tex_va, w, h, fmt);
                slot->has_img = 0;
                return dkMakeTextureHandle(tc->white_desc, samp_id);
            }
            dkImageInitialize(&slot->img, &layout, tc->img_pool->mem, off);
            dkImageViewDefaults(&slot->view, &slot->img);
            dk_tex_write_img_desc(tc, slot->desc_id, &slot->view);
            slot->alloc_w = w;
            slot->alloc_h = h;
            slot->alloc_fmt = (uint32_t)want_fmt;
            slot->alloc_cube = is_cube;
            slot->alloc_bytes = need_sz;
            slot->img_off = off;
            slot->has_img = 1;
        } else {
            /* Overwriting an image that an earlier draw may still sample. */
            dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image);
        }

        if (dxt_ok) {
            uint32_t bytes = (w / 4u) * (h / 4u) * blk_bytes;
            DkGpuAddr gpu = 0;
            void *dst = dk_upload_alloc(up, bytes, 128, &gpu);
            if (dst) {
                /* deko3d DkCopyBuf: 0, 0 = tightly packed BC1/BC2/BC3 blocks. */
                DkCopyBuf src = { gpu, 0u, 0u };
                DkImageRect rect = { 0, 0, 0, w, h, 1 };
                memcpy(dst, (const uint8_t *)((uintptr_t)g_xbox_mem_offset + tex_va), bytes);
                dkCmdBufCopyBufferToImage(cb, &src, &slot->view, &rect, 0);
                tc->transfers_dirty = 1;
            }
        } else {
            uint32_t *argb = (uint32_t *)malloc((size_t)w * h * 4u);
            if (argb) {
                Nv2aTexture nt;
                nt.offset = tex_va;
                nt.width = w;
                nt.height = h;
                nt.pitch = pitch_reg >> 16;
                nt.color = fmt;
                nt.addr_u = addr_reg & 0xFu;
                nt.addr_v = (addr_reg >> 8) & 0xFu;
                int dec_ok = (fmt == 0x0Bu)
                    ? dk_decode_indexed(tex_va, pal_va, r[base + 8], w, h, argb)
                    : nv2a_backend_decode_texture(&nt, argb);
                if (dec_ok) {
                    if (dk_tex_upload_rgba(cb, up, &slot->view, argb, w, h, w * 4u))
                        tc->transfers_dirty = 1;
                }
                free(argb);
            }
        }
    }

    slot->va = tex_va;
    slot->pal_va = pal_va;
    slot->fmt = fmt;
    slot->w = w;
    slot->h = h;
    slot->levels = levels;
    slot->is_cube = is_cube;
    slot->hash = hash;
    slot->last_used = frame_id;
    (void)pal_va;
    return dkMakeTextureHandle(slot->desc_id, samp_id);
}
