/*
 * dk_surf.c -- Render target & per-zeta Z24S8 depth buffer cache for Deko3D.
 *
 * Matches nv2a_gl.c surface sizing semantics:
 *   - w = pitch ? pitch / bpp : width; w = max(w, clip_x + width); h = clip_y + height.
 *   - Sub-clips (such as MC3's 175x451 race minimap or 128x128 clears) NEVER shrink
 *     an existing surface's (w, h, pw, ph); only larger clips grow it.
 *   - Depth buffers are keyed by (va, pw, ph) so reusing a zeta VA at another size
 *     does not clobber the main scene's Z buffer.
 *   - 64-bit bloom filters reject non-surface guest texture VAs in O(1).
 */
#include "dk_surf.h"

#include <stdio.h>
#include <string.h>

static inline uint64_t va_bloom_bit(uint32_t va)
{
    return 1ull << ((va >> 12) & 63u);
}

static void rebuild_blooms(DkSurfCache *sc)
{
    uint32_t i;
    uint64_t cb = 0, db = 0;
    for (i = 0; i < sc->count; i++) {
        if (sc->surfs[i].alloc_pw == 0)
            continue;
        if (sc->surfs[i].is_depth)
            db |= va_bloom_bit(sc->surfs[i].va);
        else
            cb |= va_bloom_bit(sc->surfs[i].va);
    }
    sc->color_bloom = cb;
    sc->depth_bloom = db;
}

void dk_surf_cache_init(DkSurfCache *sc, DkDevice dev, DkImgPool *img_pool,
                        DkTexCache *tex_cache, float scale, float small_scale,
                        int square, int z_compress)
{
    memset(sc, 0, sizeof(*sc));
    sc->dev = dev;
    sc->img_pool = img_pool;
    sc->tex_cache = tex_cache;
    sc->scale = (scale >= 0.5f && scale <= 5.0f) ? scale : 1.0f;
    sc->small_scale = (small_scale > 0.0f) ? small_scale : 0.0f;
    sc->square = square;
    sc->z_compress = z_compress;
}

/* Called only after dkQueueWaitIdle() on handheld<->docked mode changes:
 * releases all cached RT backing images immediately (preserving descriptor IDs)
 * so they are recreated cleanly at the new physical resolution. */
void dk_surf_cache_rescale(DkSurfCache *sc, float new_scale)
{
    uint32_t i;
    if (!sc)
        return;
    sc->scale = (new_scale >= 0.5f && new_scale <= 5.0f) ? new_scale : 1.0f;
    for (i = 0; i < sc->count; i++) {
        DkSurf *s = &sc->surfs[i];
        uint32_t keep_desc = s->desc_id;
        uint32_t keep_zdesc = s->z_desc_id;
        if (s->img_bytes > 0)
            dk_img_pool_free(sc->img_pool, s->img_off, s->img_bytes);
        memset(s, 0, sizeof(*s));
        s->desc_id = keep_desc;
        s->z_desc_id = keep_zdesc;
    }
    sc->color_bloom = 0;
    sc->depth_bloom = 0;
}

static void calc_phys(const DkSurfCache *sc, uint32_t w, uint32_t h, uint32_t aa_sx,
                      uint32_t *pw, uint32_t *ph)
{
    double kx = sc->scale, ky = sc->scale;
    /* Keep offscreen effect/shadow/reflection buffers (<= 512px wide, including
     * 512x512 reflection RTs) at small_scale (1x) instead of scaling them 3-6.75x. */
    if (sc->small_scale > 0.0f && w <= 512u && sc->small_scale < sc->scale)
        kx = ky = sc->small_scale;
    if (sc->square && aa_sx <= 1u && w >= 640u && h >= 400u && h <= 576u)
        kx *= (w > 640u) ? (32.0 / 27.0) : (4.0 / 3.0);
    if ((double)w * kx > 4096.0) kx = 4096.0 / (double)w;
    if ((double)h * ky > 4096.0) ky = 4096.0 / (double)h;
    *pw = (uint32_t)((double)w * kx + 0.5);
    *ph = (uint32_t)((double)h * ky + 0.5);
    if (*pw < 1u) *pw = 1u;
    if (*ph < 1u) *ph = 1u;
}

DkSurf *dk_surf_find_by_va(DkSurfCache *sc, uint32_t va)
{
    uint32_t i;
    uint64_t bit = va_bloom_bit(va);
    if (!((sc->color_bloom | sc->depth_bloom) & bit))
        return NULL;
    for (i = 0; i < sc->count; i++) {
        if (sc->surfs[i].va == va && sc->surfs[i].alloc_pw)
            return &sc->surfs[i];
    }
    return NULL;
}

DkSurf *dk_surf_find_color_by_va(DkSurfCache *sc, uint32_t va)
{
    uint32_t i;
    if (!(sc->color_bloom & va_bloom_bit(va)))
        return NULL;
    for (i = 0; i < sc->count; i++) {
        if (!sc->surfs[i].is_depth && sc->surfs[i].va == va && sc->surfs[i].alloc_pw)
            return &sc->surfs[i];
    }
    return NULL;
}

DkSurf *dk_surf_find_depth_by_va(DkSurfCache *sc, uint32_t va)
{
    uint32_t i;
    DkSurf *best = NULL;
    if (!(sc->depth_bloom & va_bloom_bit(va)))
        return NULL;
    /* Return the most recently drawn depth buffer at this VA (matches nv2a_gl.c depth_as_color). */
    for (i = 0; i < sc->count; i++) {
        DkSurf *s = &sc->surfs[i];
        if (s->is_depth && s->va == va && s->alloc_pw) {
            if (!best || s->drawn_seq >= best->drawn_seq)
                best = s;
        }
    }
    return best;
}

DkSurf *dk_surf_get_color(DkSurfCache *sc, const Nv2aSurface *s, uint32_t color_va,
                          uint32_t frame_id, int *out_fresh)
{
    uint32_t bpp = s->bytes_per_pixel ? s->bytes_per_pixel : 4u;
    uint32_t w = s->pitch ? (s->pitch / bpp) : s->width;
    uint32_t h = s->clip_y + s->height;
    uint32_t aa_sx = s->aa_sx ? s->aa_sx : 1u;
    uint32_t aa_sy = s->aa_sy ? s->aa_sy : 1u;
    uint32_t pw, ph, i;
    DkSurf *sf = NULL;
    DkImageLayoutMaker lm;
    DkImageLayout layout;
    uint32_t off;
    int evicted = 0;

    if (out_fresh) *out_fresh = 0;
    if (w < s->clip_x + s->width) w = s->clip_x + s->width;
    if (!w || !h || !color_va)
        return NULL;

    /* Look up existing color surface by VA alone. */
    if (sc->color_bloom & va_bloom_bit(color_va)) {
        for (i = 0; i < sc->count; i++) {
            if (!sc->surfs[i].is_depth && sc->surfs[i].va == color_va && sc->surfs[i].alloc_pw) {
                sf = &sc->surfs[i];
                break;
            }
        }
    }

    /* Exact nv2a_gl.c surf_get rule: a clip that fits uses the surface AS-IS
     * (NEVER shrinking w, h, pw, ph -- fixes MC3's 175x451 race minimap!). */
    if (sf && sf->w >= w && sf->h >= h) {
        uint32_t cw = (s->clip_x + s->width < sf->w) ? (s->clip_x + s->width) : sf->w;
        sf->last_used = frame_id;
        if (sf->vw_frame != frame_id || cw > sf->vw)
            sf->vw = cw;
        sf->vw_frame = frame_id;
        return sf;
    }

    /* Grow to cover both existing and new dimensions. */
    if (sf) {
        if (sf->w > w) w = sf->w;
        if (sf->h > h) h = sf->h;
    }

    calc_phys(sc, w, h, aa_sx, &pw, &ph);

    if (!sf) {
        for (i = 0; i < sc->count; i++) {
            if (sc->surfs[i].alloc_pw == 0 && !sc->surfs[i].is_depth) {
                sf = &sc->surfs[i];
                sf->va = color_va;
                if (!sf->desc_id)
                    sf->desc_id = dk_tex_alloc_desc(sc->tex_cache);
                break;
            }
        }
    }
    if (!sf) {
        if (sc->count >= DK_MAX_SURFS) {
            uint32_t oldest = 0, j;
            for (j = 1; j < sc->count; j++) {
                if (sc->surfs[j].last_used < sc->surfs[oldest].last_used)
                    oldest = j;
            }
            fprintf(stderr, "  [DK] surf cache full (%u); evicting va=0x%08X (depth=%d)\n",
                    DK_MAX_SURFS, sc->surfs[oldest].va, sc->surfs[oldest].is_depth);
            sf = &sc->surfs[oldest];
            if (sf->img_bytes > 0)
                dk_img_pool_defer_free(sc->img_pool, sf->img_off, sf->img_bytes);
            {
                uint32_t keep_desc = sf->desc_id;
                uint32_t keep_zdesc = sf->z_desc_id;
                memset(sf, 0, sizeof(*sf));
                sf->desc_id = keep_desc ? keep_desc : dk_tex_alloc_desc(sc->tex_cache);
                sf->z_desc_id = keep_zdesc;
            }
            sf->va = color_va;
            evicted = 1;
        } else {
            sf = &sc->surfs[sc->count++];
            memset(sf, 0, sizeof(*sf));
            sf->va = color_va;
            sf->desc_id = dk_tex_alloc_desc(sc->tex_cache);
        }
    }

    dkImageLayoutMakerDefaults(&lm, sc->dev);
    lm.type = DkImageType_2D;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | DkImageFlags_HwCompression;
    lm.dimensions[0] = pw;
    lm.dimensions[1] = ph;
    lm.mipLevels = 1;
    dk_fix_tile_size(&lm, ph);
    dkImageLayoutInitialize(&layout, &lm);
    {
        uint32_t sz = (uint32_t)dkImageLayoutGetSize(&layout);
        if (sf->img_bytes > 0)
            dk_img_pool_defer_free(sc->img_pool, sf->img_off, sf->img_bytes);
        off = dk_img_pool_alloc(sc->img_pool, sz, dkImageLayoutGetAlignment(&layout));
        if (off == UINT32_MAX) {
            fprintf(stderr, "  [DK] out of image pool for color surface 0x%08X %ux%u\n",
                    color_va, pw, ph);
            return sf->alloc_pw ? sf : NULL;
        }
        sf->img_off = off;
        sf->img_bytes = sz;
    }
    dkImageInitialize(&sf->color_img, &layout, sc->img_pool->mem, off);
    dkImageViewDefaults(&sf->color_view, &sf->color_img);
    dk_tex_write_img_desc(sc->tex_cache, sf->desc_id, &sf->color_view);
    sf->w = w;
    sf->h = h;
    {
        uint32_t cw = (s->clip_x + s->width < w) ? (s->clip_x + s->width) : w;
        sf->vw = cw;
        sf->vw_frame = frame_id;
    }
    sf->pw = pw;
    sf->ph = ph;
    sf->alloc_pw = pw;
    sf->alloc_ph = ph;
    sf->aa_sx = aa_sx;
    sf->aa_sy = aa_sy;
    sf->is_depth = 0;
    sf->drawn_seq = 0;
    sf->edge_seq = 0;
    sf->last_used = frame_id;
    if (evicted)
        rebuild_blooms(sc);
    else
        sc->color_bloom |= va_bloom_bit(color_va);
    if (out_fresh) *out_fresh = 1;
    fprintf(stderr, "  [DK] color surface 0x%08X %ux%u (aa %ux%u) -> %ux%u\n",
            color_va, w, h, aa_sx, aa_sy, pw, ph);
    return sf;
}

DkSurf *dk_surf_get_depth(DkSurfCache *sc, uint32_t zeta_va,
                          uint32_t lw, uint32_t lh, uint32_t ax, uint32_t ay,
                          uint32_t pw, uint32_t ph, uint32_t frame_id, int *out_fresh)
{
    uint32_t i;
    DkSurf *sf = NULL;
    DkImageLayoutMaker lm;
    DkImageLayout layout;
    uint32_t off;
    int evicted = 0;

    if (out_fresh) *out_fresh = 0;
    if (!zeta_va || !pw || !ph)
        return NULL;

    /* Key depth buffers by (va, pw, ph) (matching nv2a_gl.c depth_get). */
    if (sc->depth_bloom & va_bloom_bit(zeta_va)) {
        for (i = 0; i < sc->count; i++) {
            DkSurf *c = &sc->surfs[i];
            if (c->is_depth && c->va == zeta_va && c->pw == pw && c->ph == ph && c->alloc_pw) {
                c->lw = lw;
                c->lh = lh;
                c->ax = ax ? ax : 1u;
                c->ay = ay ? ay : 1u;
                c->last_used = frame_id;
                return c;
            }
        }
    }

    for (i = 0; i < sc->count; i++) {
        if (sc->surfs[i].alloc_pw == 0 && sc->surfs[i].is_depth) {
            sf = &sc->surfs[i];
            sf->va = zeta_va;
            if (!sf->z_desc_id)
                sf->z_desc_id = dk_tex_alloc_desc(sc->tex_cache);
            break;
        }
    }
    if (!sf && sc->count >= DK_MAX_SURFS) {
        uint32_t oldest = 0, j;
        for (j = 1; j < sc->count; j++) {
            if (sc->surfs[j].last_used < sc->surfs[oldest].last_used)
                oldest = j;
        }
        fprintf(stderr, "  [DK] surf cache full (%u); evicting va=0x%08X for depth 0x%08X %ux%u\n",
                DK_MAX_SURFS, sc->surfs[oldest].va, zeta_va, pw, ph);
        sf = &sc->surfs[oldest];
        if (sf->img_bytes > 0)
            dk_img_pool_defer_free(sc->img_pool, sf->img_off, sf->img_bytes);
        {
            uint32_t keep_desc = sf->desc_id;
            uint32_t keep_zdesc = sf->z_desc_id;
            memset(sf, 0, sizeof(*sf));
            sf->desc_id = keep_desc;
            sf->z_desc_id = keep_zdesc ? keep_zdesc : dk_tex_alloc_desc(sc->tex_cache);
        }
        sf->va = zeta_va;
        sf->is_depth = 1;
        evicted = 1;
    } else if (!sf) {
        sf = &sc->surfs[sc->count++];
        memset(sf, 0, sizeof(*sf));
        sf->va = zeta_va;
        sf->is_depth = 1;
        sf->z_desc_id = dk_tex_alloc_desc(sc->tex_cache);
    }

    /* Enable Z24S8 hardware compression for Maxwell ZBC fast-clears & 4x lower
     * depth bandwidth; zconv_pass calls dkCmdBufResolveDepthValues() before sampling. */
    dkImageLayoutMakerDefaults(&lm, sc->dev);
    lm.type = DkImageType_2D;
    lm.format = DkImageFormat_Z24S8;
    lm.flags = DkImageFlags_UsageRender | (sc->z_compress ? DkImageFlags_HwCompression : 0u);
    lm.dimensions[0] = pw;
    lm.dimensions[1] = ph;
    lm.mipLevels = 1;
    dk_fix_tile_size(&lm, ph);
    dkImageLayoutInitialize(&layout, &lm);
    {
        uint32_t sz = (uint32_t)dkImageLayoutGetSize(&layout);
        off = dk_img_pool_alloc(sc->img_pool, sz, dkImageLayoutGetAlignment(&layout));
        if (off == UINT32_MAX) {
            fprintf(stderr, "  [DK] out of image pool for depth surface 0x%08X %ux%u\n",
                    zeta_va, pw, ph);
            return NULL;
        }
        sf->img_off = off;
        sf->img_bytes = sz;
    }
    dkImageInitialize(&sf->depth_img, &layout, sc->img_pool->mem, off);
    dkImageViewDefaults(&sf->depth_view, &sf->depth_img);
    dkImageViewDefaults(&sf->depth_sample_view, &sf->depth_img);
    sf->depth_sample_view.dsSource = DkDsSource_Depth;
    dk_tex_write_img_desc(sc->tex_cache, sf->z_desc_id, &sf->depth_sample_view);
    sf->w = lw;
    sf->h = lh;
    sf->lw = lw;
    sf->lh = lh;
    sf->ax = ax ? ax : 1u;
    sf->ay = ay ? ay : 1u;
    sf->pw = pw;
    sf->ph = ph;
    sf->alloc_pw = pw;
    sf->alloc_ph = ph;
    sf->drawn_seq = 0;
    sf->cload_seq = 0;
    sf->last_used = frame_id;
    if (evicted)
        rebuild_blooms(sc);
    else
        sc->depth_bloom |= va_bloom_bit(zeta_va);
    if (out_fresh) *out_fresh = 1;
    fprintf(stderr, "  [DK] depth surface 0x%08X %ux%u -> %ux%u (Z24S8)\n", zeta_va, lw, lh, pw, ph);
    return sf;
}
