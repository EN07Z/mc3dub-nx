/*
 * dk_tex.h -- Texture cache, descriptor sets, sampler cache, mips & cubemaps for Deko3D.
 */
#ifndef NV2A_DK_TEX_H
#define NV2A_DK_TEX_H

#include <deko3d.h>
#include <stdint.h>

#define DK_MAX_IMG_DESCS  2048u
#define DK_MAX_SAMP_DESCS 256u

typedef struct DkTexCache DkTexCache;

/* Coalescing free-list allocator over a large DkImage MemBlock, with per-frame
 * deferred frees so in-flight GPU frames never read recycled memory. */
#define DK_IMG_MAX_FREE    2048u
#define DK_IMG_DEFER_MAX   1024u
#define DK_IMG_DEFER_SLOTS 3u

typedef struct {
    uint32_t off;
    uint32_t size;
} DkImgFreeBlk;

typedef struct {
    DkDevice     dev;
    DkMemBlock   mem;
    uint32_t     size;
    uint32_t     off;
    uint32_t     cur_slot;
    uint32_t     free_bytes;
    uint32_t     free_count;
    DkImgFreeBlk free_list[DK_IMG_MAX_FREE];
    uint32_t     defer_count[DK_IMG_DEFER_SLOTS];
    DkImgFreeBlk defer_list[DK_IMG_DEFER_SLOTS][DK_IMG_DEFER_MAX];
} DkImgPool;

int      dk_img_pool_init(DkImgPool *p, DkDevice dev, uint32_t size);
void     dk_img_pool_destroy(DkImgPool *p);
uint32_t dk_img_pool_alloc(DkImgPool *p, uint32_t sz, uint32_t align);
void     dk_img_pool_free(DkImgPool *p, uint32_t off, uint32_t sz);
void     dk_img_pool_defer_free(DkImgPool *p, uint32_t off, uint32_t sz);
void     dk_img_pool_drain_slot(DkImgPool *p, uint32_t slot);
void     dk_img_pool_reset(DkImgPool *p);

/* Upload ring (CPU-uncached, GPU-cached) for staging textures, vertices, indices, UBOs. */
typedef struct {
    DkMemBlock mem;
    uint8_t   *cpu;
    DkGpuAddr  gpu;
    uint32_t   size;
    uint32_t   off;
    uint32_t   slot_base;
    uint32_t   slot_size;
} DkUploadRing;

int      dk_upload_init(DkUploadRing *r, DkDevice dev, uint32_t total_size, uint32_t slots);
void     dk_upload_destroy(DkUploadRing *r);
void     dk_upload_begin_slot(DkUploadRing *r, uint32_t slot);
void    *dk_upload_alloc(DkUploadRing *r, uint32_t size, uint32_t align, DkGpuAddr *out_gpu);

typedef struct DkTexEntry {
    uint32_t    va;
    uint32_t    pal_va;
    uint32_t    fmt;
    uint32_t    w, h, levels, mips;
    uint32_t    is_cube;
    uint32_t    face_bytes;
    uint32_t    hash32;
    uint32_t    rewrites;
    uint32_t    last_change_frame;
    uint32_t    desc_id;
    uint32_t    last_used;
    uint32_t    last_checked;
    uint32_t    alloc_w, alloc_h;
    uint32_t    alloc_fmt;   /* DkImageFormat */
    uint32_t    alloc_cube;
    uint32_t    alloc_mips;
    uint32_t    alloc_bytes;
    uint32_t    img_off;
    uint8_t     has_img;
    uint8_t     in_hash;
    uint8_t     is_dynamic;
    DkImage     img;
    DkImageView view;
} DkTexEntry;

int  dk_tex_cache_init(DkTexCache **out, DkDevice dev, DkImgPool *img_pool,
                       DkMemBlock desc_mem, uint32_t img_desc_off, uint32_t samp_desc_off);
void dk_tex_cache_destroy(DkTexCache *tc);

/* Deko3D 0.5.0 tile-size fix (from SwitchWakerHD / thug2-nx): avoids layout
 * vs descriptor mismatch on block-linear 2D images of 6-8 GOB-row height. */
void dk_fix_tile_size(DkImageLayoutMaker *m, uint32_t rows);

/* Returns nonzero (and clears flag) if descriptors or copy-engine transfers
 * occurred since the last check, so barriers/invalidations are exact. */
int dk_tex_take_descs_dirty(DkTexCache *tc);
int dk_tex_take_transfers_dirty(DkTexCache *tc);

/* Bind the descriptor sets once per command buffer. */
void dk_tex_bind_sets(DkTexCache *tc, DkCmdBuf cb);

/* Allocate an image descriptor slot (for render targets, movie planes, etc.). */
uint32_t dk_tex_alloc_desc(DkTexCache *tc);
void     dk_tex_write_img_desc(DkTexCache *tc, uint32_t desc_id, const DkImageView *view);

/* Get/create a cached sampler descriptor ID for explicit settings. */
uint32_t dk_tex_get_sampler(DkTexCache *tc, DkFilter min_f, DkFilter mag_f,
                            DkMipFilter mip_f, DkWrapMode wu, DkWrapMode wv,
                            float max_aniso, float lod_bias);

/* Fast O(1) NV2A sampler lookup from SET_TEXTURE_ADDRESS & SET_TEXTURE_FILTER. */
uint32_t dk_tex_get_nv_sampler(DkTexCache *tc, uint32_t addr_reg, uint32_t filter_reg,
                               int has_mips, float aniso, float lod_bias);

/* 1x1 white 2D fallback and 1x1 black cubemap fallback descriptors (never NULL). */
uint32_t dk_tex_white_desc(DkTexCache *tc);
uint32_t dk_tex_black_cube_desc(DkTexCache *tc);
uint32_t dk_tex_default_sampler(DkTexCache *tc);

/* Return logical (w, h) and whether stage `st` uses linear (texel-space) UVs. */
int dk_tex_stage_info(const uint32_t *r, int st, uint32_t *out_w, uint32_t *out_h, int *out_is_lin);

/* Bytes per cube face (including mip chain, rounded to 128-byte NV2A alignment). */
uint32_t dk_tex_cube_face_bytes(uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels);

/* Resolve & upload (if new/changed) an NV2A texture stage `st` from regs `r`.
 * want_cube = 1 when shader stage declares samplerCube (guaranteed to return a
 * Cubemap descriptor, never a 2D descriptor). */
DkResHandle dk_tex_bind_stage(DkTexCache *tc, DkCmdBuf cb, DkUploadRing *up,
                              const uint32_t *r, int st,
                              uint32_t tex_va, uint32_t pal_va,
                              uint32_t frame_id, int want_cube,
                              int mips_on, float aniso, float lod_bias,
                              float out_scale[2]);

/* Upload a raw RGBA8/BGRA8 image into an existing DkImage via staging buffer. */
int dk_tex_upload_rgba(DkCmdBuf cb, DkUploadRing *up, const DkImageView *dst,
                       const void *pixels, uint32_t w, uint32_t h, uint32_t row_bytes);

/* Upload a raw R8 image (e.g. movie Y/U/V plane). */
int dk_tex_upload_r8(DkCmdBuf cb, DkUploadRing *up, const DkImageView *dst,
                     const void *pixels, uint32_t w, uint32_t h, uint32_t stride);

/* Ensure the 1x1 white 2D and 1x1 black cubemap fallback uploads ran once. */
void dk_tex_ensure_uploaded(DkTexCache *tc, DkCmdBuf cb, DkUploadRing *up);

/* Take & reset per-interval texture cache counters for profiling. */
void dk_tex_take_stats(DkTexCache *tc, uint32_t *st_hit, uint32_t *fast_hit,
                       uint32_t *h_samp, uint32_t *h_full, uint32_t *uploads);

#endif /* NV2A_DK_TEX_H */
