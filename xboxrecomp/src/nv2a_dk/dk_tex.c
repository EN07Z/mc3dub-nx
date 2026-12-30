/*
 * dk_tex.c -- Deko3D texture cache, descriptor pool, O(1) sampler cache,
 *             DXT mipmap chains, 6-face cubemaps, and fast Morton decoders.
 *
 * Key CPU optimizations (matching nv2a_gl.c):
 *   - 4096-bucket hash table for O(1) DkTexEntry lookup (was O(1536) scan).
 *   - Once-per-frame change check for static textures (last_checked == frame_id && !rewrites).
 *   - Exact tex_own_bytes() + fast 256-word bytes_hash() for static swizzled/DXT
 *     textures; dual-chain 16-byte bytes_hash_full() only for linear / rewritten textures.
 *   - Direct 1024-entry O(1) NV2A sampler LUT (eliminates O(N) memcmp scan per stage).
 *   - Reusable static decode buffer + fast Morton-LUT decoders for 0x06/0x07,
 *     0x0B paletted, 0x00/0x02/0x03/0x04/0x05/0x19 swizzled, and 0x12/0x1E linear.
 *   - Guaranteed 1x1 black Cubemap fallback descriptor whenever a shader declares
 *     samplerCube so Maxwell TEX.CUBE never reads a 2D descriptor or uninitialized faces.
 */
#include "dk_tex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dk_pack.h"
#include "dk_state.h"
#include "nv2a_backend.h"

extern ptrdiff_t g_xbox_mem_offset;

static inline uint32_t align_up(uint32_t v, uint32_t a)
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

    /* Absorb all adjacent left/right free blocks so bridging frees never leave
     * fragmented pairs in free_list over multi-hour sessions. */
    for (;;) {
        int merged = 0;
        for (i = 0; i < p->free_count; i++) {
            DkImgFreeBlk *b = &p->free_list[i];
            if (b->off + b->size == off) {
                off = b->off;
                sz += b->size;
                p->free_bytes -= b->size;
                p->free_list[i] = p->free_list[--p->free_count];
                merged = 1;
                break;
            }
            if (off + sz == b->off) {
                sz += b->size;
                p->free_bytes -= b->size;
                p->free_list[i] = p->free_list[--p->free_count];
                merged = 1;
                break;
            }
        }
        if (!merged)
            break;
    }

    if (off + sz == p->off) {
        p->off = off;
        return;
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

/* ── Texture & Sampler Cache ───────────────────────────────────────── */

typedef struct {
    DkSampler key;
    uint32_t  id;
} DkSampSlot;

#define DK_TEX_SLOTS   1536u
#define DK_TEX_BUCKETS 4096u
#define DK_SAMP_LUT_SZ 1024u

struct DkTexCache {
    DkDevice             dev;
    DkImgPool           *img_pool;
    DkMemBlock           desc_mem;
    DkGpuAddr            img_desc_gpu;
    DkGpuAddr            samp_desc_gpu;
    DkImageDescriptor   *img_descs;
    DkSamplerDescriptor *samp_descs;
    uint32_t             img_desc_used;
    uint32_t             samp_desc_used;

    DkSampSlot           samps[DK_MAX_SAMP_DESCS];
    uint16_t             nv_samp_lut[DK_SAMP_LUT_SZ]; /* 0 = unset, else id + 1 */

    DkTexEntry           entries[DK_TEX_SLOTS];
    uint32_t             entry_count;
    uint16_t             ht_head[DK_TEX_BUCKETS];     /* 0 = empty, else idx + 1 */
    uint16_t             ht_next[DK_TEX_SLOTS];

    /* Reusable scratch buffer & Morton LUT (zero malloc/free per upload). */
    uint32_t            *decode_buf;
    size_t               decode_cap;
    uint32_t             swz_w, swz_h;
    uint32_t             swz_x[4096];
    uint32_t             swz_y[4096];

    DkImage              white_img;
    DkImageView          white_view;
    uint32_t             white_desc;
    DkImage              black_cube_img;
    DkImageView          black_cube_view;
    uint32_t             black_cube_desc;
    uint32_t             default_samp;
    int                  fallbacks_uploaded;
    int                  descs_dirty;
    int                  transfers_dirty;

    uint32_t             stat_st_hit;
    uint32_t             stat_fast_hit;
    uint32_t             stat_h_samp;
    uint32_t             stat_h_full;
    uint32_t             stat_uploads;

    /* Per-stage last-hit shortcut for consecutive draws with identical static textures. */
    struct {
        uint32_t    frame_id;
        uint32_t    tex_va, pal_va;
        uint32_t    fmt_reg, addr_reg, filter_reg, rect_reg;
        int         want_cube;
        DkResHandle handle;
        float       scale[2];
    } last_st[4];
};

static inline uint32_t tex_bucket(uint32_t va, uint32_t fmt, uint32_t w, uint32_t h, uint32_t is_cube)
{
    uint32_t k = (va >> 4) ^ (fmt * 2654435761u) ^ (w * 40503u) ^ (h * 12289u) ^ (is_cube * 7919u);
    return (k ^ (k >> 12)) & (DK_TEX_BUCKETS - 1u);
}

static void tex_ht_add(DkTexCache *tc, uint32_t idx)
{
    DkTexEntry *e = &tc->entries[idx];
    uint32_t b = tex_bucket(e->va, e->fmt, e->w, e->h, e->is_cube);
    tc->ht_next[idx] = tc->ht_head[b];
    tc->ht_head[b] = (uint16_t)(idx + 1u);
    e->in_hash = 1;
}

static void tex_ht_del(DkTexCache *tc, uint32_t idx)
{
    DkTexEntry *e = &tc->entries[idx];
    uint32_t b;
    uint16_t *pp;
    if (!e->in_hash)
        return;
    b = tex_bucket(e->va, e->fmt, e->w, e->h, e->is_cube);
    pp = &tc->ht_head[b];
    while (*pp) {
        uint32_t cur = (uint32_t)(*pp) - 1u;
        if (cur == idx) {
            *pp = tc->ht_next[idx];
            tc->ht_next[idx] = 0;
            e->in_hash = 0;
            return;
        }
        pp = &tc->ht_next[cur];
    }
    e->in_hash = 0;
}

int dk_tex_take_descs_dirty(DkTexCache *tc)
{
    int d;
    if (!tc) return 0;
    d = tc->descs_dirty;
    tc->descs_dirty = 0;
    return d;
}

int dk_tex_take_transfers_dirty(DkTexCache *tc)
{
    int d;
    if (!tc) return 0;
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

    /* 1x1 white 2D fallback texture. */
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

    /* 1x1 transparent-black Cubemap fallback (for samplerCube stages). */
    dkImageLayoutMakerDefaults(&lm, dev);
    lm.type = DkImageType_Cubemap;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = 1;
    lm.dimensions[1] = 1;
    lm.dimensions[2] = 6;
    lm.mipLevels = 1;
    dkImageLayoutInitialize(&layout, &lm);
    off = dk_img_pool_alloc(img_pool, (uint32_t)dkImageLayoutGetSize(&layout),
                            dkImageLayoutGetAlignment(&layout));
    if (off == UINT32_MAX) {
        free(tc);
        return 0;
    }
    dkImageInitialize(&tc->black_cube_img, &layout, img_pool->mem, off);
    dkImageViewDefaults(&tc->black_cube_view, &tc->black_cube_img);
    tc->black_cube_desc = dk_tex_alloc_desc(tc);
    dk_tex_write_img_desc(tc, tc->black_cube_desc, &tc->black_cube_view);

    tc->default_samp = dk_tex_get_sampler(tc, DkFilter_Linear, DkFilter_Linear,
                                          DkMipFilter_None,
                                          DkWrapMode_ClampToEdge, DkWrapMode_ClampToEdge,
                                          1.0f, 0.0f);
    *out = tc;
    return 1;
}

void dk_tex_cache_destroy(DkTexCache *tc)
{
    if (!tc) return;
    free(tc->decode_buf);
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

uint32_t dk_tex_get_nv_sampler(DkTexCache *tc, uint32_t addr_reg, uint32_t filter_reg,
                               int has_mips, float aniso, float lod_bias)
{
    /* Exact nv2a_gl.c bind_stage filter decoding (nibble 0 -> Linear, only == 1 -> Nearest). */
    DkWrapMode wu = dk_conv_wrap(addr_reg & 0xFu);
    DkWrapMode wv = dk_conv_wrap((addr_reg >> 8) & 0xFu);
    uint32_t nmin = (filter_reg >> 16) & 0xFFu;
    int mag_near = ((filter_reg >> 24) & 0xFu) == 1u;
    int use_mip = has_mips && (nmin >= 3u && nmin <= 6u);
    int min_near = use_mip ? (nmin == 3u || nmin == 5u) : (nmin == 1u);
    int aniso_on = (use_mip && !min_near && aniso > 1.0f) ? 1 : 0;
    uint32_t key = ((uint32_t)wu & 7u)
                 | (((uint32_t)wv & 7u) << 3)
                 | ((uint32_t)min_near << 6)
                 | ((uint32_t)mag_near << 7)
                 | ((uint32_t)use_mip << 8)
                 | ((uint32_t)aniso_on << 9);
    uint16_t cached = tc->nv_samp_lut[key];
    if (cached)
        return (uint32_t)(cached - 1u);
    {
        uint32_t id = dk_tex_get_sampler(tc,
                                         min_near ? DkFilter_Nearest : DkFilter_Linear,
                                         mag_near ? DkFilter_Nearest : DkFilter_Linear,
                                         use_mip ? DkMipFilter_Linear : DkMipFilter_None,
                                         wu, wv,
                                         aniso_on ? aniso : 1.0f,
                                         use_mip ? lod_bias : 0.0f);
        tc->nv_samp_lut[key] = (uint16_t)(id + 1u);
        return id;
    }
}

uint32_t dk_tex_white_desc(DkTexCache *tc) { return tc->white_desc; }
uint32_t dk_tex_black_cube_desc(DkTexCache *tc) { return tc->black_cube_desc; }
uint32_t dk_tex_default_sampler(DkTexCache *tc) { return tc->default_samp; }

int dk_tex_upload_rgba(DkCmdBuf cb, DkUploadRing *up, const DkImageView *dst,
                       const void *pixels, uint32_t w, uint32_t h, uint32_t row_bytes)
{
    uint32_t total = row_bytes * h;
    DkGpuAddr gpu = 0;
    void *mem = dk_upload_alloc(up, total, 128, &gpu);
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
    DkCopyBuf src = { gpu, (row == w) ? 0u : row, 0u };
    DkImageRect rect = { 0, 0, 0, w, h, 1 };
    uint32_t y;
    if (!mem || !pixels || !w || !h || stride == 0 || (int32_t)stride < 0)
        return 0;
    for (y = 0; y < h; y++)
        memcpy(mem + y * row, (const uint8_t *)pixels + y * stride, w);
    dkCmdBufCopyBufferToImage(cb, &src, dst, &rect, 0);
    return 1;
}

void dk_tex_ensure_uploaded(DkTexCache *tc, DkCmdBuf cb, DkUploadRing *up)
{
    static const uint32_t white = 0xFFFFFFFFu;
    static const uint32_t zero = 0x00000000u;
    uint32_t f;
    if (tc->fallbacks_uploaded)
        return;
    if (!dk_tex_upload_rgba(cb, up, &tc->white_view, &white, 1, 1, 4))
        return;
    for (f = 0; f < 6u; f++) {
        DkImageView fv = tc->black_cube_view;
        fv.type = DkImageType_2D;
        fv.layerOffset = (uint16_t)f;
        fv.layerCount = 1;
        dk_tex_upload_rgba(cb, up, &fv, &zero, 1, 1, 4);
    }
    tc->fallbacks_uploaded = 1;
    tc->transfers_dirty = 1;
}

/* ── Fast NV2A Texture Sizing & Hashing (exact nv2a_gl.c semantics) ── */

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

static uint32_t tex_texel_bytes(uint32_t color)
{
    switch (color) {
    case 0x00: case 0x01: case 0x0B: case 0x19:
        return 1;
    case 0x02: case 0x03: case 0x04: case 0x05:
    case 0x1A: case 0x27: case 0x28: case 0x29:
    case 0x2C: case 0x2D:
        return 2;
    default:
        return 4;
    }
}

static uint32_t tex_level_bytes(uint32_t color, uint32_t w, uint32_t h)
{
    if (color == 0x0C) return ((w + 3u) / 4u) * ((h + 3u) / 4u) * 8u;
    if (color == 0x0E || color == 0x0F) return ((w + 3u) / 4u) * ((h + 3u) / 4u) * 16u;
    return w * h * tex_texel_bytes(color);
}

static uint32_t tex_own_bytes(uint32_t color, uint32_t w, uint32_t h,
                              uint32_t pitch, uint32_t levels)
{
    uint32_t total = 0, l;
    if (pitch)
        return pitch * h;
    if (levels < 1u) levels = 1u;
    for (l = 0; l < levels && l < 13u; l++) {
        uint32_t lw = (w >> l) ? (w >> l) : 1u;
        uint32_t lh = (h >> l) ? (h >> l) : 1u;
        total += tex_level_bytes(color, lw, lh);
        if (lw == 1u && lh == 1u)
            break;
    }
    return total;
}

uint32_t dk_tex_cube_face_bytes(uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels)
{
    uint32_t n = 0, l;
    if (!levels) levels = 1u;
    for (l = 0; l < levels && l < 13u; l++) {
        n += tex_level_bytes(fmt, w, h);
        w = w > 1u ? w / 2u : 1u;
        h = h > 1u ? h / 2u : 1u;
    }
    return (n + 127u) & ~127u;
}

/* Fast 16-point 64-bit sampled hash for static textures (4x fewer DRAM cache
 * misses than 64-point; catches VRAM recycling immediately, while any detected
 * change upgrades to bytes_hash_full for exact byte verification). */
static uint32_t bytes_hash(uint32_t va, uint32_t bytes)
{
    const uint8_t *mem = (const uint8_t *)((uintptr_t)g_xbox_mem_offset + va);
    uint64_t h = 1469598103934665603ull ^ bytes, tail;
    uint32_t step, i;

    if (bytes < 8u) {
        for (i = 0; i < bytes; i++)
            h = (h ^ mem[i]) * 1099511628211ull;
        return (uint32_t)(h ^ (h >> 32));
    }
    step = bytes / 24u;
    if (step < 8u) step = 8u;
    step &= ~7u;
    /* Keep step an odd multiple of 8 bytes so samples sweep across X and Y
     * instead of landing on column x=0 of every Nth scanline. */
    if (bytes >= 256u) step |= 8u;
    for (i = 0; i + 8u <= bytes; i += step) {
        uint64_t w;
        memcpy(&w, mem + i, 8);
        h = (h ^ w) * 1099511628211ull;
    }
    memcpy(&tail, mem + bytes - 8u, 8);
    h = (h ^ tail) * 1099511628211ull;
    return (uint32_t)(h ^ (h >> 32));
}

/* Full dual-chain 16-byte hash for linear / CPU-rewritten textures (matches nv2a_gl.c). */
static uint32_t bytes_hash_full(uint32_t va, uint32_t bytes)
{
    const uint8_t *mem = (const uint8_t *)((uintptr_t)g_xbox_mem_offset + va);
    uint64_t h0 = 1469598103934665603ull ^ bytes;
    uint64_t h1 = 0x9E3779B97F4A7C15ull;
    uint32_t i;

    for (i = 0; i + 16u <= bytes; i += 16u) {
        uint64_t a, b;
        memcpy(&a, mem + i, 8);
        memcpy(&b, mem + i + 8u, 8);
        h0 = (h0 ^ a) * 1099511628211ull;
        h1 = (h1 ^ b) * 0xBF58476D1CE4E5B9ull;
    }
    for (; i < bytes; i++)
        h0 = (h0 ^ mem[i]) * 1099511628211ull;
    h0 ^= h1 * 31u;
    return (uint32_t)(h0 ^ (h0 >> 32));
}

/* ── Fast Morton Swizzle LUT & Decoders ────────────────────────────── */

static uint32_t swizzle_index(uint32_t u, uint32_t v, uint32_t w, uint32_t h)
{
    uint32_t out = 0, bit = 0, mw = w - 1u, mh = h - 1u, m;
    for (m = 1u; mw >= m || mh >= m; m <<= 1) {
        if (mw >= m) { if (u & m) out |= 1u << bit; bit++; }
        if (mh >= m) { if (v & m) out |= 1u << bit; bit++; }
    }
    return out;
}

static void ensure_swizzle_lut(DkTexCache *tc, uint32_t w, uint32_t h)
{
    uint32_t i;
    if (tc->swz_w == w && tc->swz_h == h)
        return;
    for (i = 0; i < w && i < 4096u; i++)
        tc->swz_x[i] = swizzle_index(i, 0, w, h);
    for (i = 0; i < h && i < 4096u; i++)
        tc->swz_y[i] = swizzle_index(0, i, w, h);
    tc->swz_w = w;
    tc->swz_h = h;
}

static inline uint32_t bits8(uint32_t v, int n)
{
    return (v * 255u) / ((1u << n) - 1u);
}

static int dk_decode_indexed(DkTexCache *tc, uint32_t va, uint32_t pal_va,
                             uint32_t pal_reg, uint32_t w, uint32_t h, uint32_t *out)
{
    const uint8_t *mem;
    const uint8_t *idx;
    const uint32_t *pal;
    uint32_t entries, x, y;

    if (!g_xbox_mem_offset || !va || !pal_va || !(pal_reg & ~0x3Fu) || !w || !h || w > 4096u || h > 4096u)
        return 0;
    ensure_swizzle_lut(tc, w, h);
    mem = (const uint8_t *)g_xbox_mem_offset;
    idx = mem + va;
    pal = (const uint32_t *)(mem + pal_va);
    entries = 256u >> ((pal_reg >> 2) & 3u);
    for (y = 0; y < h; y++) {
        uint32_t sy = tc->swz_y[y];
        uint32_t *row = out + (size_t)y * w;
        for (x = 0; x < w; x++) {
            uint32_t pi = idx[tc->swz_x[x] | sy];
            row[x] = (pi < entries) ? pal[pi] : pal[0];
        }
    }
    return 1;
}

static int dk_decode_swizzled_small(DkTexCache *tc, uint32_t va, uint32_t color,
                                    uint32_t w, uint32_t h, uint32_t *out)
{
    const uint8_t *mem = (const uint8_t *)((uintptr_t)g_xbox_mem_offset + va);
    const uint16_t *m16 = (const uint16_t *)mem;
    uint32_t x, y;

    if (!(color <= 0x05u && color != 0x01u) && color != 0x19u)
        return 0;
    if (w > 4096u || h > 4096u)
        return 0;
    ensure_swizzle_lut(tc, w, h);
    for (y = 0; y < h; y++) {
        uint32_t *row = out + (size_t)y * w;
        uint32_t sy = tc->swz_y[y];
        switch (color) {
        case 0x02:
        case 0x03:
            for (x = 0; x < w; x++) {
                uint32_t t = m16[tc->swz_x[x] | sy];
                row[x] = (color == 0x03u || (t & 0x8000u) ? 0xFF000000u : 0u)
                       | (bits8((t >> 10) & 0x1Fu, 5) << 16)
                       | (bits8((t >> 5)  & 0x1Fu, 5) << 8)
                       |  bits8(t & 0x1Fu, 5);
            }
            break;
        case 0x04:
            for (x = 0; x < w; x++) {
                uint32_t t = m16[tc->swz_x[x] | sy];
                row[x] = (bits8((t >> 12) & 0xFu, 4) << 24)
                       | (bits8((t >> 8)  & 0xFu, 4) << 16)
                       | (bits8((t >> 4)  & 0xFu, 4) << 8)
                       |  bits8(t & 0xFu, 4);
            }
            break;
        case 0x05:
            for (x = 0; x < w; x++) {
                uint32_t t = m16[tc->swz_x[x] | sy];
                row[x] = 0xFF000000u
                       | (bits8((t >> 11) & 0x1Fu, 5) << 16)
                       | (bits8((t >> 5)  & 0x3Fu, 6) << 8)
                       |  bits8(t & 0x1Fu, 5);
            }
            break;
        case 0x00:
            for (x = 0; x < w; x++) {
                uint32_t t = mem[tc->swz_x[x] | sy];
                row[x] = 0xFF000000u | (t << 16) | (t << 8) | t;
            }
            break;
        case 0x19:
            for (x = 0; x < w; x++)
                row[x] = ((uint32_t)mem[tc->swz_x[x] | sy] << 24) | 0x00FFFFFFu;
            break;
        }
    }
    return 1;
}

static uint32_t *ensure_decode_buf(DkTexCache *tc, size_t pixels)
{
    if (pixels > tc->decode_cap) {
        uint32_t *nb = (uint32_t *)realloc(tc->decode_buf, pixels * 4u);
        if (!nb) return NULL;
        tc->decode_buf = nb;
        tc->decode_cap = pixels;
    }
    return tc->decode_buf;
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

static uint32_t nv_tex_dim(uint32_t fmt_reg, int shift)
{
    return 1u << ((fmt_reg >> shift) & 0xFu);
}

int dk_tex_stage_info(const uint32_t *r, int st, uint32_t *out_w, uint32_t *out_h, int *out_is_lin)
{
    uint32_t base = (0x1B00u + (uint32_t)st * 0x40u) / 4u;
    uint32_t fmt_reg = r[base + 1];
    uint32_t rect_reg = r[base + 7];
    uint32_t fmt = (fmt_reg >> 8) & 0xFFu;
    int is_lin = !dk_tex_size_from_format(fmt);
    uint32_t w = is_lin ? (rect_reg >> 16) : nv_tex_dim(fmt_reg, 20);
    uint32_t h = is_lin ? (rect_reg & 0xFFFFu) : nv_tex_dim(fmt_reg, 24);
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    if (out_is_lin) *out_is_lin = is_lin;
    return (w > 0 && h > 0 && w <= 4096u && h <= 4096u);
}

static void upload_one_layer(DkTexCache *tc, DkCmdBuf cb, DkUploadRing *up,
                             const DkImageView *dst_view,
                             uint32_t va, uint32_t pal_va, uint32_t pal_reg,
                             uint32_t fmt, uint32_t w, uint32_t h,
                             uint32_t pitch, uint32_t addr_reg,
                             int dxt_ok, uint32_t blk_bytes, uint32_t n_mips)
{
    const uint8_t *mem = (const uint8_t *)g_xbox_mem_offset;

    if (dxt_ok) {
        uint32_t l, off = 0;
        for (l = 0; l < n_mips; l++) {
            uint32_t lw = (w >> l) ? (w >> l) : 1u;
            uint32_t lh = (h >> l) ? (h >> l) : 1u;
            uint32_t bytes = ((lw + 3u) / 4u) * ((lh + 3u) / 4u) * blk_bytes;
            DkGpuAddr gpu = 0;
            void *dst = dk_upload_alloc(up, bytes, 128, &gpu);
            if (dst) {
                DkCopyBuf src = { gpu, 0u, 0u };
                DkImageRect rect = { 0, 0, 0, lw, lh, 1 };
                DkImageView mv = *dst_view;
                mv.mipLevelOffset = (uint8_t)l;
                mv.mipLevelCount = 1;
                memcpy(dst, mem + va + off, bytes);
                dkCmdBufCopyBufferToImage(cb, &src, &mv, &rect, 0);
                tc->transfers_dirty = 1;
            }
            off += bytes;
            if (lw == 1u && lh == 1u)
                break;
        }
        return;
    }

    /* Direct fast path for linear A8R8G8B8 (0x12) and X8R8G8B8 (0x1E) without intermediate decode buffer. */
    if ((fmt == 0x12u || fmt == 0x1Eu) && pitch >= w * 4u) {
        uint32_t row_bytes = w * 4u;
        uint32_t total = row_bytes * h;
        DkGpuAddr gpu = 0;
        uint8_t *dst = (uint8_t *)dk_upload_alloc(up, total, 128, &gpu);
        if (dst) {
            DkCopyBuf src = { gpu, 0u, 0u };
            DkImageRect rect = { 0, 0, 0, w, h, 1 };
            const uint8_t *sp = mem + va;
            if (fmt == 0x12u) {
                if (pitch == row_bytes) {
                    memcpy(dst, sp, total);
                } else {
                    uint32_t y;
                    for (y = 0; y < h; y++)
                        memcpy(dst + (size_t)y * row_bytes, sp + (size_t)y * pitch, row_bytes);
                }
            } else {
                uint32_t y, x;
                for (y = 0; y < h; y++) {
                    const uint32_t *srow = (const uint32_t *)(sp + (size_t)y * pitch);
                    uint32_t *drow = (uint32_t *)(dst + (size_t)y * row_bytes);
                    for (x = 0; x < w; x++)
                        drow[x] = srow[x] | 0xFF000000u;
                }
            }
            dkCmdBufCopyBufferToImage(cb, &src, dst_view, &rect, 0);
            tc->transfers_dirty = 1;
        }
        return;
    }

    /* Fast path for swizzled A8R8G8B8 (0x06) / X8R8G8B8 (0x07) with optional mip chain. */
    if (fmt == 0x06u || fmt == 0x07u) {
        uint32_t *buf = ensure_decode_buf(tc, (size_t)w * h);
        const uint32_t *src32 = (const uint32_t *)(mem + va);
        uint32_t fill = (fmt == 0x07u) ? 0xFF000000u : 0u;
        uint32_t l;
        size_t off = 0;
        if (!buf) return;
        for (l = 0; l < n_mips; l++) {
            uint32_t lw = (w >> l) ? (w >> l) : 1u;
            uint32_t lh = (h >> l) ? (h >> l) : 1u;
            uint32_t x, y;
            DkImageView mv = *dst_view;
            mv.mipLevelOffset = (uint8_t)l;
            mv.mipLevelCount = 1;
            ensure_swizzle_lut(tc, lw, lh);
            for (y = 0; y < lh; y++) {
                uint32_t sy = tc->swz_y[y];
                uint32_t *row = buf + (size_t)y * lw;
                const uint32_t *ls = src32 + off;
                for (x = 0; x < lw; x++)
                    row[x] = ls[tc->swz_x[x] | sy] | fill;
            }
            if (dk_tex_upload_rgba(cb, up, &mv, buf, lw, lh, lw * 4u))
                tc->transfers_dirty = 1;
            off += (size_t)lw * lh;
            if (lw == 1u && lh == 1u)
                break;
        }
        return;
    }

    {
        uint32_t *buf = ensure_decode_buf(tc, (size_t)w * h);
        int ok;
        if (!buf) return;
        if (fmt == 0x0Bu) {
            ok = dk_decode_indexed(tc, va, pal_va, pal_reg, w, h, buf);
        } else if (dk_decode_swizzled_small(tc, va, fmt, w, h, buf)) {
            ok = 1;
        } else {
            Nv2aTexture nt;
            nt.offset = va;
            nt.width = w;
            nt.height = h;
            nt.pitch = pitch;
            nt.color = fmt;
            nt.addr_u = addr_reg & 0xFu;
            nt.addr_v = (addr_reg >> 8) & 0xFu;
            ok = nv2a_backend_decode_texture(&nt, buf);
        }
        if (ok && dk_tex_upload_rgba(cb, up, dst_view, buf, w, h, w * 4u))
            tc->transfers_dirty = 1;
    }
}

DkResHandle dk_tex_bind_stage(DkTexCache *tc, DkCmdBuf cb, DkUploadRing *up,
                              const uint32_t *r, int st,
                              uint32_t tex_va, uint32_t pal_va,
                              uint32_t frame_id, int want_cube,
                              int mips_on, float aniso, float lod_bias,
                              float out_scale[2])
{
    uint32_t base = (0x1B00u + (uint32_t)st * 0x40u) / 4u;
    uint32_t fmt_reg = r[base + 1];
    uint32_t addr_reg = r[base + 2];
    uint32_t ctrl0 = r[base + 3];
    uint32_t pitch_reg = r[base + 4];
    uint32_t filter_reg = r[base + 5];
    uint32_t rect_reg = r[base + 7];
    uint32_t fmt = (fmt_reg >> 8) & 0xFFu;
    uint32_t is_cube = want_cube ? 1u : 0u;
    uint32_t is_lin = !dk_tex_size_from_format(fmt);
    uint32_t w, h, levels, pitch, face_bytes = 0;
    uint32_t hash32, b, hi, slot_idx = UINT32_MAX;
    DkTexEntry *slot = NULL;
    uint32_t fallback_desc = want_cube ? tc->black_cube_desc : tc->white_desc;

    out_scale[0] = 1.0f;
    out_scale[1] = 1.0f;

    if (!(ctrl0 & 0x40000000u) || !r[base] || !tex_va || !g_xbox_mem_offset)
        return dkMakeTextureHandle(fallback_desc, tc->default_samp);
    if (want_cube && !(fmt_reg & 4u))
        return dkMakeTextureHandle(tc->black_cube_desc, tc->default_samp);

    /* Fast path: consecutive draws on the same stage with identical static texture regs. */
    if ((unsigned)st < 4u) {
        if (tc->last_st[st].frame_id == frame_id &&
            tc->last_st[st].tex_va == tex_va &&
            tc->last_st[st].pal_va == pal_va &&
            tc->last_st[st].fmt_reg == fmt_reg &&
            tc->last_st[st].addr_reg == addr_reg &&
            tc->last_st[st].filter_reg == filter_reg &&
            tc->last_st[st].rect_reg == rect_reg &&
            tc->last_st[st].want_cube == want_cube) {
            out_scale[0] = tc->last_st[st].scale[0];
            out_scale[1] = tc->last_st[st].scale[1];
            tc->stat_st_hit++;
            return tc->last_st[st].handle;
        }
    }

    if (is_lin) {
        w = rect_reg >> 16;
        h = rect_reg & 0xFFFFu;
        pitch = pitch_reg >> 16;
    } else {
        w = nv_tex_dim(fmt_reg, 20);
        h = nv_tex_dim(fmt_reg, 24);
        pitch = 0;
    }
    if (w == 0 || h == 0 || w > 4096u || h > 4096u)
        return dkMakeTextureHandle(fallback_desc, tc->default_samp);

    if (is_lin) {
        out_scale[0] = 1.0f / (float)w;
        out_scale[1] = 1.0f / (float)h;
    }

    levels = (fmt_reg >> 16) & 0xFu;
    if (levels == 0) levels = 1u;
    if (is_cube) {
        if (w != h)
            return dkMakeTextureHandle(tc->black_cube_desc, tc->default_samp);
        face_bytes = dk_tex_cube_face_bytes(fmt, w, h, levels);
    }

    /* O(1) hash-table lookup by (va, fmt, w, h, is_cube, levels). */
    b = tex_bucket(tex_va, fmt, w, h, is_cube);
    for (hi = tc->ht_head[b]; hi; hi = tc->ht_next[hi - 1u]) {
        DkTexEntry *e = &tc->entries[hi - 1u];
        if (e->has_img && e->va == tex_va && e->fmt == fmt &&
            e->w == w && e->h == h && e->is_cube == is_cube &&
            e->levels == levels) {
            slot = e;
            slot_idx = hi - 1u;
            break;
        }
    }

    /* Decay dynamic status: a one-time VRAM reuse checks every draw for 4 frames,
     * then returns to O(1) once-per-frame verification; genuinely dynamic textures
     * (e.g. MC3 mid-frame swizzled text buffer) stay checked on every draw until
     * 120 consecutive unchanged frames. */
    {
        int must_recheck = 0;
        if (slot) {
            if (slot->is_dynamic && (frame_id - slot->last_change_frame) > 120u)
                slot->is_dynamic = 0;
            if (slot->is_dynamic ||
                (slot->last_change_frame != 0u && (frame_id - slot->last_change_frame) <= 4u))
                must_recheck = 1;
        }

        /* Fast path: static textures are verified at most ONCE per frame! */
        if (slot && slot->last_checked == frame_id && !must_recheck) {
            uint32_t samp_id = dk_tex_get_nv_sampler(tc, addr_reg, filter_reg,
                                                     slot->mips > 1u, aniso, lod_bias);
            DkResHandle h = dkMakeTextureHandle(slot->desc_id, samp_id);
            slot->last_used = frame_id;
            tc->stat_fast_hit++;
            if ((unsigned)st < 4u) {
                tc->last_st[st].frame_id = frame_id;
                tc->last_st[st].tex_va = tex_va;
                tc->last_st[st].pal_va = pal_va;
                tc->last_st[st].fmt_reg = fmt_reg;
                tc->last_st[st].addr_reg = addr_reg;
                tc->last_st[st].filter_reg = filter_reg;
                tc->last_st[st].rect_reg = rect_reg;
                tc->last_st[st].want_cube = want_cube;
                tc->last_st[st].handle = h;
                tc->last_st[st].scale[0] = out_scale[0];
                tc->last_st[st].scale[1] = out_scale[1];
            }
            return h;
        }

        /* Compute content hash: linear CPU-written textures (Bink movies, UI)
         * and dynamic textures always use full dual-chain hash (matches nv2a_gl.c);
         * static swizzled/DXT textures use fast sampled hash. */
        {
            uint32_t own = is_cube ? (face_bytes * 6u) : tex_own_bytes(fmt, w, h, pitch, levels);
            if (!is_cube && (is_lin || must_recheck)) {
                hash32 = bytes_hash_full(tex_va, own);
                tc->stat_h_full++;
            } else {
                hash32 = bytes_hash(tex_va, own);
                tc->stat_h_samp++;
            }
            if (fmt == 0x0Bu && pal_va)
                hash32 ^= bytes_hash(pal_va, 1024u) * 31u;
        }

        if (slot && slot->hash32 == hash32) {
            uint32_t samp_id = dk_tex_get_nv_sampler(tc, addr_reg, filter_reg,
                                                     slot->mips > 1u, aniso, lod_bias);
            DkResHandle h = dkMakeTextureHandle(slot->desc_id, samp_id);
            slot->last_used = frame_id;
            slot->last_checked = frame_id;
            if (!must_recheck && (unsigned)st < 4u) {
                tc->last_st[st].frame_id = frame_id;
                tc->last_st[st].tex_va = tex_va;
                tc->last_st[st].pal_va = pal_va;
                tc->last_st[st].fmt_reg = fmt_reg;
                tc->last_st[st].addr_reg = addr_reg;
                tc->last_st[st].filter_reg = filter_reg;
                tc->last_st[st].rect_reg = rect_reg;
                tc->last_st[st].want_cube = want_cube;
                tc->last_st[st].handle = h;
                tc->last_st[st].scale[0] = out_scale[0];
                tc->last_st[st].scale[1] = out_scale[1];
            }
            return h;
        }
    }
    if (slot) {
        if (slot->last_change_frame != 0u && (frame_id - slot->last_change_frame) <= 30u)
            slot->is_dynamic = 1;
        slot->last_change_frame = frame_id;
        slot->rewrites++;
    }

    /* Allocate a new cache entry (or evict oldest entry past 3 in-flight frames). */
    if (!slot) {
        if (tc->entry_count < DK_TEX_SLOTS) {
            slot_idx = tc->entry_count++;
            slot = &tc->entries[slot_idx];
            slot->desc_id = dk_tex_alloc_desc(tc);
        } else {
            uint32_t oldest = UINT32_MAX, i;
            for (i = 0; i < DK_TEX_SLOTS; i++) {
                if (frame_id - tc->entries[i].last_used >= 4u) {
                    if (oldest == UINT32_MAX || tc->entries[i].last_used < tc->entries[oldest].last_used)
                        oldest = i;
                }
            }
            if (oldest == UINT32_MAX) {
                uint32_t samp_id = dk_tex_get_nv_sampler(tc, addr_reg, filter_reg, 0, aniso, lod_bias);
                return dkMakeTextureHandle(fallback_desc, samp_id);
            }
            tex_ht_del(tc, oldest);
            slot_idx = oldest;
            slot = &tc->entries[oldest];
            slot->rewrites = 0;
            slot->last_change_frame = 0;
            slot->is_dynamic = 0;
        }
    }

    /* Decide Deko3D image format and mip level count. */
    {
        DkImageFormat dk_fmt = DkImageFormat_BGRA8_Unorm;
        uint32_t blk_bytes = 0;
        int dxt_ok = nv_is_dxt(fmt, &dk_fmt, &blk_bytes) &&
                     (w >= 4u && h >= 4u && (w % 4u) == 0 && (h % 4u) == 0);
        DkImageFormat want_fmt = dxt_ok ? dk_fmt : DkImageFormat_BGRA8_Unorm;
        uint32_t n_mips = 1u;

        /* Upload native mip chains for power-of-two 2D DXT and swizzled 32-bit textures. */
        if (!is_cube && mips_on && levels > 1u &&
            w > 1u && h > 1u && !(w & (w - 1u)) && !(h & (h - 1u))) {
            if (dxt_ok) {
                uint32_t l, lw = w, lh = h;
                for (l = 1u; l < levels; l++) {
                    lw = lw > 1u ? lw >> 1 : 1u;
                    lh = lh > 1u ? lh >> 1 : 1u;
                    if (lw < 4u || lh < 4u)
                        break;
                    n_mips++;
                }
            } else if (fmt == 0x06u || fmt == 0x07u) {
                uint32_t l, lw = w, lh = h;
                for (l = 1u; l < levels; l++) {
                    lw = lw > 1u ? lw >> 1 : 1u;
                    lh = lh > 1u ? lh >> 1 : 1u;
                    n_mips++;
                    if (lw == 1u && lh == 1u)
                        break;
                }
            }
        }

        int can_reuse = slot->has_img &&
                        slot->alloc_w == w && slot->alloc_h == h &&
                        slot->alloc_fmt == (uint32_t)want_fmt &&
                        slot->alloc_cube == is_cube &&
                        slot->alloc_mips == n_mips;

        if (!can_reuse) {
            DkImageLayoutMaker lm;
            DkImageLayout layout;
            uint32_t off, need_sz, need_al;

            if (slot->has_img && slot->alloc_bytes > 0) {
                dk_img_pool_defer_free(tc->img_pool, slot->img_off, slot->alloc_bytes);
                slot->alloc_bytes = 0;
            }

            dkImageLayoutMakerDefaults(&lm, tc->dev);
            lm.type = is_cube ? DkImageType_Cubemap : DkImageType_2D;
            lm.format = want_fmt;
            lm.dimensions[0] = w;
            lm.dimensions[1] = h;
            lm.dimensions[2] = is_cube ? 6u : 0u;
            lm.mipLevels = n_mips;
            /* Apply deko3d 0.5.0 tile-height fix unconditionally for all 2D and
             * cubemap textures (including mipmapped DXT h=32 signs where rows=8
             * triggers TwoGobs vs OneGob mismatch and blacks out half of mip 0). */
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
                {
                    uint32_t samp_id = dk_tex_get_nv_sampler(tc, addr_reg, filter_reg, 0, aniso, lod_bias);
                    return dkMakeTextureHandle(fallback_desc, samp_id);
                }
            }
            dkImageInitialize(&slot->img, &layout, tc->img_pool->mem, off);
            dkImageViewDefaults(&slot->view, &slot->img);
            dk_tex_write_img_desc(tc, slot->desc_id, &slot->view);
            slot->alloc_w = w;
            slot->alloc_h = h;
            slot->alloc_fmt = (uint32_t)want_fmt;
            slot->alloc_cube = is_cube;
            slot->alloc_mips = n_mips;
            slot->alloc_bytes = need_sz;
            slot->img_off = off;
            slot->has_img = 1;
        } else if (frame_id - slot->last_used < 4u) {
            /* Overwriting an image that an in-flight draw may still sample. */
            dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image);
        }

        if (is_cube) {
            uint32_t f;
            for (f = 0; f < 6u; f++) {
                DkImageView fv = slot->view;
                fv.type = DkImageType_2D;
                fv.layerOffset = (uint16_t)f;
                fv.layerCount = 1;
                upload_one_layer(tc, cb, up, &fv, tex_va + f * face_bytes, pal_va, r[base + 8],
                                 fmt, w, h, 0, addr_reg, dxt_ok, blk_bytes, 1u);
            }
        } else {
            upload_one_layer(tc, cb, up, &slot->view, tex_va, pal_va, r[base + 8],
                             fmt, w, h, pitch, addr_reg, dxt_ok, blk_bytes, n_mips);
        }

        if (!slot->in_hash) {
            slot->va = tex_va;
            slot->fmt = fmt;
            slot->w = w;
            slot->h = h;
            slot->is_cube = is_cube;
            tex_ht_add(tc, slot_idx);
        }
        slot->pal_va = pal_va;
        slot->levels = levels;
        slot->mips = n_mips;
        slot->face_bytes = face_bytes;
        slot->hash32 = hash32;
        slot->last_used = frame_id;
        slot->last_checked = frame_id;
        tc->stat_uploads++;

        {
            uint32_t samp_id = dk_tex_get_nv_sampler(tc, addr_reg, filter_reg,
                                                     slot->mips > 1u, aniso, lod_bias);
            return dkMakeTextureHandle(slot->desc_id, samp_id);
        }
    }
}

void dk_tex_take_stats(DkTexCache *tc, uint32_t *st_hit, uint32_t *fast_hit,
                       uint32_t *h_samp, uint32_t *h_full, uint32_t *uploads)
{
    if (!tc) return;
    if (st_hit)   *st_hit = tc->stat_st_hit;
    if (fast_hit) *fast_hit = tc->stat_fast_hit;
    if (h_samp)   *h_samp = tc->stat_h_samp;
    if (h_full)   *h_full = tc->stat_h_full;
    if (uploads)  *uploads = tc->stat_uploads;
    tc->stat_st_hit = 0;
    tc->stat_fast_hit = 0;
    tc->stat_h_samp = 0;
    tc->stat_h_full = 0;
    tc->stat_uploads = 0;
}
