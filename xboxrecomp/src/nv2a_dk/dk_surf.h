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
    uint32_t    w, h;               /* logical title pixels (never shrinks on sub-clips) */
    uint32_t    vw;                 /* widest logical clip width drawn in vw_frame */
    uint32_t    vw_frame;
    uint32_t    pw, ph;             /* scaled physical pixels */
    uint32_t    alloc_pw, alloc_ph; /* allocated DkImage dimensions */
    uint32_t    img_off, img_bytes; /* offset/size in img_pool for deferred free */
    uint32_t    aa_sx, aa_sy;
    uint32_t    lw, lh, ax, ay;     /* depth only: last color target's logical dims & AA */
    uint32_t    drawn_seq;          /* bumped on draw/clear */
    uint32_t    cload_seq;          /* seq of colour image loaded into this zeta */
    uint32_t    edge_seq;           /* seq when rt_edge_fill last ran */
    uint32_t    last_used;          /* frame_id for LRU eviction */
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
    float       small_scale;
    int         square;
    int         z_compress;
    uint32_t    seq;
    uint64_t    color_bloom;
    uint64_t    depth_bloom;
    DkSurf      surfs[DK_MAX_SURFS];
    uint32_t    count;
} DkSurfCache;

void    dk_surf_cache_init(DkSurfCache *sc, DkDevice dev, DkImgPool *img_pool,
                           DkTexCache *tex_cache, float scale, float small_scale,
                           int square, int z_compress);
void    dk_surf_cache_rescale(DkSurfCache *sc, float new_scale);
DkSurf *dk_surf_get_color(DkSurfCache *sc, const Nv2aSurface *s, uint32_t color_va,
                          uint32_t frame_id, int *out_fresh);
DkSurf *dk_surf_get_depth(DkSurfCache *sc, uint32_t zeta_va,
                          uint32_t lw, uint32_t lh, uint32_t ax, uint32_t ay,
                          uint32_t pw, uint32_t ph, uint32_t frame_id, int *out_fresh);
DkSurf *dk_surf_find_by_va(DkSurfCache *sc, uint32_t va);
DkSurf *dk_surf_find_color_by_va(DkSurfCache *sc, uint32_t va);
DkSurf *dk_surf_find_depth_by_va(DkSurfCache *sc, uint32_t va);

#endif /* NV2A_DK_SURF_H */
