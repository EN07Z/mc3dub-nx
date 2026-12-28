/*
 * dk_surf.h -- Render targets (DkImage) and per-zeta Z24S8 depth cache.
 */
#ifndef NV2A_DK_SURF_H
#define NV2A_DK_SURF_H

#include <deko3d.h>
#include <stdint.h>

#include "dk_tex.h"
#include "nv2a_backend.h"

#define DK_MAX_SURFS 64u

typedef struct {
    uint32_t    va;
    uint32_t    w, h;         /* active logical title pixels */
    uint32_t    vw, vh;       /* drawn width/height (e.g. 720x480) */
    uint32_t    pw, ph;       /* active scaled physical pixels */
    uint32_t    alloc_pw, alloc_ph; /* allocated DkImage dimensions */
    uint32_t    img_off, img_bytes; /* offset/size in img_pool for safe free */
    uint32_t    aa_sx, aa_sy;
    uint32_t    drawn_seq;    /* bumped on draw/clear */
    uint32_t    cload_seq;    /* seq of colour image loaded into this zeta */
    uint32_t    desc_id;
    uint32_t    z_desc_id;
    int         is_depth;
    DkImage     color_img;
    DkImageView color_view;
    DkImage     depth_img;
    DkImageView depth_view;
    DkImageView depth_sample_view;
} DkSurf;

typedef struct {
    DkDevice    dev;
    DkImgPool  *img_pool;
    DkTexCache *tex_cache;
    float       scale;
    int         square;
    uint32_t    seq;
    DkSurf      surfs[DK_MAX_SURFS];
    uint32_t    count;
} DkSurfCache;

void    dk_surf_cache_init(DkSurfCache *sc, DkDevice dev, DkImgPool *img_pool,
                           DkTexCache *tex_cache, float scale, int square);
DkSurf *dk_surf_get_color(DkSurfCache *sc, const Nv2aSurface *s, uint32_t color_va);
DkSurf *dk_surf_get_depth(DkSurfCache *sc, uint32_t zeta_va, uint32_t w, uint32_t h,
                          uint32_t pw, uint32_t ph);
DkSurf *dk_surf_find_by_va(DkSurfCache *sc, uint32_t va);
DkSurf *dk_surf_find_color_by_va(DkSurfCache *sc, uint32_t va);
DkSurf *dk_surf_find_depth_by_va(DkSurfCache *sc, uint32_t va);

#endif /* NV2A_DK_SURF_H */
