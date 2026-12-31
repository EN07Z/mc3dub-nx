/*
 * dk_pack.h -- Shared binary format for precompiled DKSH Maxwell shader packs
 *              (mc3dub.dkpk) used by both tools/dk_shaders.py and nv2a_dk.
 *
 * Deko3D accepts only precompiled DKSH modules; there is no runtime GLSL or
 * SPIR-V compiler. Every shader is keyed by an FNV-1a 64-bit hash.
 *
 * UBO layouts below are std140 and padded to 256 bytes (DK_UNIFORM_BUF_ALIGNMENT).
 */
#ifndef NV2A_DK_PACK_H
#define NV2A_DK_PACK_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DK_PACK_MAGIC   0x4B504B44u  /* "DKPK" little-endian */
#define DK_PACK_VERSION 1u

#define DK_STAGE_VERTEX   0u
#define DK_STAGE_FRAGMENT 1u

/* NVPC progcache.bin record (mirrors nv2a_gl.c). */
#define DK_PROG_REC_MAGIC 0x4350564Eu /* "NVPC" */

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t entry_count;
    uint32_t table_offset;
    uint32_t data_offset;
    uint32_t flags;
    uint32_t reserved[2];
} DkPackHeader;

typedef struct {
    uint64_t key;
    uint32_t stage;       /* DK_STAGE_VERTEX or DK_STAGE_FRAGMENT */
    uint32_t dksh_offset; /* relative to file start */
    uint32_t dksh_size;
    uint32_t reserved;
} DkPackEntry;

/* FNV-1a 64-bit helper (identical in tools/dk_shaders.py). */
static inline uint64_t dk_fnv1a64(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    while (n--)
        h = (h ^ (uint64_t)*p++) * 1099511628211ull;
    return h;
}

#define DK_FNV64_BASIS 14695981039346656037ull

static inline uint64_t dk_fixed_key(const char *name)
{
    return dk_fnv1a64(DK_FNV64_BASIS, name, strlen(name));
}

/* Game vertex shader key:
 *   xform == 1 (fixed-function / pre-transformed): "game:vs:fixed"
 *   xform == 2 (vertex program): FNV-1a of "game:vs:vp:" + vp_start + slots up to FINAL */
static inline uint64_t dk_game_vs_fixed_key(void)
{
    return dk_fixed_key("game:vs:fixed");
}

static inline uint64_t dk_game_vs_vp_key(const uint32_t (*prog)[4],
                                         uint32_t slots, uint32_t vp_start)
{
    uint64_t h = dk_fnv1a64(DK_FNV64_BASIS, "game:vs:vp:", 11);
    uint32_t pc;
    h = dk_fnv1a64(h, &vp_start, sizeof vp_start);
    if (prog && vp_start < slots) {
        for (pc = vp_start; pc < slots; pc++) {
            h = dk_fnv1a64(h, prog[pc], 16);
            if (prog[pc][3] & 1u) /* FINAL */
                break;
        }
    }
    return h;
}

/* Canonicalize Nv2aPshKey (37 uint32_t words: 8x4 stage ICW/OCW + control +
 * final0 + final1 + shader_program + other_input) by zeroing inactive combiner
 * stages and unused texture-stage/other-input bits so stale registers left
 * behind by prior multi-stage draws never create spurious cache misses. */
static inline void dk_canonicalize_psh_words(uint32_t w[37])
{
    uint32_t nst = w[32] & 0xFFu;
    uint32_t i, sh, omask = 0u;
    if (nst > 8u)
        nst = 8u;
    for (i = nst; i < 8u; i++) {
        w[0u  + i] = 0u;
        w[8u  + i] = 0u;
        w[16u + i] = 0u;
        w[24u + i] = 0u;
    }
    sh = w[35] & 0xFFFFFu;
    w[35] = sh;
    if (((sh >> 10) & 0x1Fu) == 15u || ((sh >> 10) & 0x1Fu) == 16u)
        omask |= 0x000F0000u;
    if (((sh >> 15) & 0x1Fu) == 15u || ((sh >> 15) & 0x1Fu) == 16u)
        omask |= 0x00F00000u;
    w[36] &= omask;
}

/* Game fragment shader keys:
 *   dk_game_fs_key:       fast Early-Z variant (no alpha-test discard, no signed-blend)
 *   dk_game_fs_atez_key:  Early-Z + branchless alpha-test (dw==0 && st==0, no signed-blend)
 *   dk_game_fs_atest_key: Late-Z + branchless alpha-test (dw==1 || st==1, no signed-blend)
 *   dk_game_fs_sgn_key:   Early-Z + branchless alpha-test + signed-blend two-pass */
static inline uint64_t dk_game_fs_key(const void *psh_key, size_t psh_key_size)
{
    uint64_t h = dk_fnv1a64(DK_FNV64_BASIS, "game:fs:", 8);
    return dk_fnv1a64(h, psh_key, psh_key_size);
}

static inline uint64_t dk_game_fs_atez_key(const void *psh_key, size_t psh_key_size)
{
    uint64_t h = dk_fnv1a64(DK_FNV64_BASIS, "game:fs:atez:", 13);
    return dk_fnv1a64(h, psh_key, psh_key_size);
}

static inline uint64_t dk_game_fs_atest_key(const void *psh_key, size_t psh_key_size)
{
    uint64_t h = dk_fnv1a64(DK_FNV64_BASIS, "game:fs:at:", 11);
    return dk_fnv1a64(h, psh_key, psh_key_size);
}

static inline uint64_t dk_game_fs_sgn_key(const void *psh_key, size_t psh_key_size)
{
    uint64_t h = dk_fnv1a64(DK_FNV64_BASIS, "game:fs:sgn:", 12);
    return dk_fnv1a64(h, psh_key, psh_key_size);
}

/* ── Fixed-pass shader names ───────────────────────────────────────── */
#define DK_SH_VS_FULLSCREEN    "fixed:vs_fullscreen"
#define DK_SH_VS_PRESENT       "fixed:vs_present"
#define DK_SH_FS_COLOR_TO_DEPTH "fixed:fs_color_to_depth"
#define DK_SH_FS_ZCONV         "fixed:fs_zconv"
#define DK_SH_FS_MOVIE_YUV     "fixed:fs_movie_yuv"
#define DK_SH_FS_UI_SCALE      "fixed:fs_ui_scale"
#define DK_SH_FS_PRESENT_FXAA  "fixed:fs_present_fxaa"
#define DK_SH_FS_PRESENT_FAST  "fixed:fs_present_fast"
#define DK_SH_FS_PRESENT_BARS  "fixed:fs_present_bars"
#define DK_SH_FS_FILL_STEADY   "fixed:fs_fill_steady"
#define DK_SH_FS_TOUCHPAD      "fixed:fs_touchpad"
#define DK_SH_FS_PLACEHOLDER   "fixed:fs_placeholder"
#define DK_SH_VS_FALLBACK      "fixed:vs_fallback"
#define DK_SH_FS_FALLBACK      "fixed:fs_fallback"

/* ── UBO binding slots (explicit, no defaults, 256-byte aligned) ───── */
#define DK_UBO_VS_FRAME   0u  /* DkVsUniforms (vertex stage binding 0) */
#define DK_UBO_VS_CONSTS  1u  /* vec4 c[192]  (vertex stage binding 1) */
#define DK_UBO_FS_FRAME   0u  /* DkFsUniforms (fragment stage binding 0) */
#define DK_UBO_FIXED      0u  /* Fixed-pass uniforms (stage binding 0) */

/* Fixed-size std140 UBOs (all multiples of 256 bytes). */
typedef struct {
    float u_surf[4];      /* 2/W, 2/H, 1/zmax, snap_x */
    float u_vpoff[4];     /* fixed-function viewport offset */
    float u_aa[4];        /* aa_sx, aa_sy, snap_y, (float)xform */
    float u_m[4][4];      /* composite matrix rows (FFP) */
    float u_mv[4][4];     /* model-view rows (fog distance) */
    float u_tm[16][4];    /* 4 texture matrices (4 rows each) */
    float u_fogplane[4];
    float u_fog0[4];      /* enabled, gen, eq, abs */
    float u_fog1[4];      /* param0, param1, 0, 0 */
    float _pad[2][4];     /* total: 32 * 16 = 512 bytes */
} DkVsUniforms;

/* Exact 512-byte FS UBO (32 vec4s). */
typedef struct {
    float   u_tscale[4][4]; /* 4 */
    float   u_c0[8][4];     /* 12 */
    float   u_c1[8][4];     /* 20 */
    float   u_fc0[4];       /* 21 */
    float   u_fc1[4];       /* 22 */
    float   u_fogcolor[4];  /* 23 */
    int32_t u_alpha_func;   /* 24.x */
    float   u_alpha_ref;    /* 24.y */
    int32_t u_sgn;          /* 24.z */
    int32_t _pad0;          /* 24.w */
    float   _pad[8][4];     /* 32 -> 512 bytes */
} DkFsUniforms;

/* Exact 256-byte fixed-pass UBO (16 vec4s). */
typedef struct {
    float p0[4];
    float p1[4];
    float p2[4];
    float p3[4];
    float p4[4];
    float p5[4];
    float p6[4];
    float p7[4];
    float _pad[8][4];
} DkFixedUniforms;

/* Vertex program constants block: 192 * 16 = 3072 bytes (multiple of 256). */
typedef struct {
    float c[192][4];
} DkVsConsts;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(DkVsUniforms) == 512, "DkVsUniforms must be 512 bytes");
_Static_assert(sizeof(DkFsUniforms) == 512, "DkFsUniforms must be 512 bytes");
_Static_assert(sizeof(DkFixedUniforms) == 256, "DkFixedUniforms must be 256 bytes");
_Static_assert(sizeof(DkVsConsts) == 3072, "DkVsConsts must be 3072 bytes");
#endif

#endif /* NV2A_DK_PACK_H */
