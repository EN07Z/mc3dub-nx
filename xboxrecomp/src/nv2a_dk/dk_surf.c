/*
 * dk_surf.c -- Render target & per-zeta Z24S8 depth buffer cache for Deko3D.
 */
#include "dk_surf.h"

#include <stdio.h>
#include <string.h>

void dk_surf_cache_init(DkSurfCache *sc, DkDevice dev, DkImgPool *img_pool,
                        DkTexCache *tex_cache, float scale, int square)
{
    memset(sc, 0, sizeof(*sc));
    sc->dev = dev;
    sc->img_pool = img_pool;
    sc->tex_cache = tex_cache;
    sc->scale = (scale >= 0.5f && scale <= 5.0f) ? scale : 1.0f;
    sc->square = square;
}

static void calc_phys(const DkSurfCache *sc, uint32_t w, uint32_t h,
                      uint32_t *pw, uint32_t *ph)
{
    float sx = sc->scale, sy = sc->scale;
    if (sc->square && w == 720u && h == 480u) {
        /* Anamorphic 16:9 -> square pixels (e.g. 1.5 -> 1280x720). */
        sx = sc->scale * (16.0f / 9.0f) / (720.0f / 480.0f);
    }
    *pw = (uint32_t)((float)w * sx + 0.5f);
    *ph = (uint32_t)((float)h * sy + 0.5f);
    if (*pw < 1) *pw = 1;
    if (*ph < 1) *ph = 1;
    if (*pw > 4096) *pw = 4096;
    if (*ph > 4096) *ph = 4096;
}

DkSurf *dk_surf_find_by_va(DkSurfCache *sc, uint32_t va)
{
    uint32_t i;
    for (i = 0; i < sc->count; i++) {
        if (sc->surfs[i].va == va)
            return &sc->surfs[i];
    }
    return NULL;
}

DkSurf *dk_surf_find_color_by_va(DkSurfCache *sc, uint32_t va)
{
    uint32_t i;
    for (i = 0; i < sc->count; i++) {
        if (!sc->surfs[i].is_depth && sc->surfs[i].va == va)
            return &sc->surfs[i];
    }
    return NULL;
}

DkSurf *dk_surf_find_depth_by_va(DkSurfCache *sc, uint32_t va)
{
    uint32_t i;
    for (i = 0; i < sc->count; i++) {
        if (sc->surfs[i].is_depth && sc->surfs[i].va == va)
            return &sc->surfs[i];
    }
    return NULL;
}

DkSurf *dk_surf_get_color(DkSurfCache *sc, const Nv2aSurface *s, uint32_t color_va)
{
    uint32_t w = s->width ? s->width : 720u;
    uint32_t h = s->height ? s->height : 480u;
    uint32_t pw, ph, i;
    DkSurf *sf = NULL;
    DkImageLayoutMaker lm;
    DkImageLayout layout;
    uint32_t off;

    calc_phys(sc, w, h, &pw, &ph);
    /* Look up by VA alone (matching nv2a_gl.c surf_get): MC3 re-clips the
     * same surface VA (e.g. 0x82FE2000 512x512 -> 512x280 -> 512x112). */
    for (i = 0; i < sc->count; i++) {
        if (!sc->surfs[i].is_depth && sc->surfs[i].va == color_va) {
            sf = &sc->surfs[i];
            break;
        }
    }
    if (sf) {
        if (pw <= sf->alloc_pw && ph <= sf->alloc_ph) {
            sf->w = w;
            sf->h = h;
            /* Preserve full drawn size across transient sub-clip clears (e.g. 128x128 alpha clear). */
            if (w >= sf->vw && h >= sf->vh) {
                sf->vw = w;
                sf->vh = h;
            }
            sf->pw = pw;
            sf->ph = ph;
            sf->aa_sx = s->aa_sx ? s->aa_sx : 1;
            sf->aa_sy = s->aa_sy ? s->aa_sy : 1;
            return sf;
        }
        /* Grow in-place if the title asks for a larger clip at the same VA. */
        if (sf->alloc_pw > pw) pw = sf->alloc_pw;
        if (sf->alloc_ph > ph) ph = sf->alloc_ph;
    } else {
        if (sc->count >= DK_MAX_SURFS) {
            uint32_t oldest = 0, j;
            for (j = 1; j < sc->count; j++) {
                if (sc->surfs[j].drawn_seq < sc->surfs[oldest].drawn_seq)
                    oldest = j;
            }
            fprintf(stderr, "  [DK] surf cache full (%u); evicting va=0x%08X\n",
                    DK_MAX_SURFS, sc->surfs[oldest].va);
            sf = &sc->surfs[oldest];
            if (sf->img_bytes > 0)
                dk_img_pool_defer_free(sc->img_pool, sf->img_off, sf->img_bytes);
            sf->va = color_va;
            sf->alloc_pw = 0;
            sf->alloc_ph = 0;
            sf->img_bytes = 0;
            sf->drawn_seq = 0;
            sf->cload_seq = 0;
            if (!sf->desc_id)
                sf->desc_id = dk_tex_alloc_desc(sc->tex_cache);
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
    sf->vw = w;
    sf->vh = h;
    sf->pw = pw;
    sf->ph = ph;
    sf->alloc_pw = pw;
    sf->alloc_ph = ph;
    sf->aa_sx = s->aa_sx ? s->aa_sx : 1;
    sf->aa_sy = s->aa_sy ? s->aa_sy : 1;
    sf->is_depth = 0;
    fprintf(stderr, "  [DK] color surface 0x%08X %ux%u -> %ux%u\n", color_va, w, h, pw, ph);
    return sf;
}

DkSurf *dk_surf_get_depth(DkSurfCache *sc, uint32_t zeta_va, uint32_t w, uint32_t h,
                          uint32_t pw, uint32_t ph)
{
    uint32_t i;
    DkSurf *sf = NULL;
    DkImageLayoutMaker lm;
    DkImageLayout layout;
    uint32_t off;

    for (i = 0; i < sc->count; i++) {
        if (sc->surfs[i].is_depth && sc->surfs[i].va == zeta_va) {
            sf = &sc->surfs[i];
            break;
        }
    }
    if (sf) {
        if (pw <= sf->alloc_pw && ph <= sf->alloc_ph) {
            sf->w = w;
            sf->h = h;
            sf->pw = pw;
            sf->ph = ph;
            return sf;
        }
        if (sf->alloc_pw > pw) pw = sf->alloc_pw;
        if (sf->alloc_ph > ph) ph = sf->alloc_ph;
    } else {
        if (sc->count >= DK_MAX_SURFS) {
            fprintf(stderr, "  [DK] surf cache full (%u) for depth va=0x%08X\n",
                    DK_MAX_SURFS, zeta_va);
            return NULL;
        }
        sf = &sc->surfs[sc->count++];
        memset(sf, 0, sizeof(*sf));
        sf->va = zeta_va;
        sf->is_depth = 1;
        sf->z_desc_id = dk_tex_alloc_desc(sc->tex_cache);
    }

    dkImageLayoutMakerDefaults(&lm, sc->dev);
    lm.type = DkImageType_2D;
    lm.format = DkImageFormat_Z24S8;
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_HwCompression;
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
            fprintf(stderr, "  [DK] out of image pool for depth surface 0x%08X %ux%u\n",
                    zeta_va, pw, ph);
            return sf->alloc_pw ? sf : NULL;
        }
        sf->img_off = off;
        sf->img_bytes = sz;
    }
    dkImageInitialize(&sf->depth_img, &layout, sc->img_pool->mem, off);
    dkImageViewDefaults(&sf->depth_view, &sf->depth_img);
    dkImageViewDefaults(&sf->depth_sample_view, &sf->depth_img);
    sf->depth_sample_view.dsSource = DkDsSource_Depth;
    dk_tex_write_img_desc(sc->tex_cache, sf->z_desc_id, &sf->depth_sample_view);
    sf->w = w;
    sf->h = h;
    sf->pw = pw;
    sf->ph = ph;
    sf->alloc_pw = pw;
    sf->alloc_ph = ph;
    fprintf(stderr, "  [DK] depth surface 0x%08X %ux%u -> %ux%u (Z24S8)\n", zeta_va, w, h, pw, ph);
    return sf;
}
