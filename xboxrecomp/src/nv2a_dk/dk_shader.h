/*
 * dk_shader.h -- Precompiled DKSH shader pack loader and cache for Deko3D.
 */
#ifndef NV2A_DK_SHADER_H
#define NV2A_DK_SHADER_H

#include <deko3d.h>
#include <stdint.h>

#include "dk_pack.h"

typedef struct DkShaderCache DkShaderCache;

/* Initialize shader cache from a DKPK file on disk (or fallback path).
 * Uses `code_mem` (created with DkMemBlockFlags_Code), strictly leaving the
 * final DK_SHADER_CODE_UNUSABLE_SIZE (1 KiB) untouched. */
int dk_shader_cache_init(DkShaderCache **out, DkMemBlock code_mem,
                         const char *pack_path, const char *missing_log_path);
void dk_shader_cache_destroy(DkShaderCache *c);

/* Look up a shader by key & stage. Loads its DKSH into code_mem on first use.
 * Returns NULL if missing (logs once). */
const DkShader *dk_shader_get(DkShaderCache *c, uint64_t key, uint32_t stage);

/* Fixed-pass shader helpers (may return NULL if pack wasn't loaded). */
const DkShader *dk_shader_fixed(DkShaderCache *c, const char *name, uint32_t stage);
const DkShader *dk_shader_fallback_vs(DkShaderCache *c);
const DkShader *dk_shader_fallback_fs(DkShaderCache *c);

/* Record a missing game shader ProgRec to missing_log_path (once per key). */
void dk_shader_note_missing(DkShaderCache *c, uint64_t key, uint32_t stage,
                            const void *prog_rec, size_t prog_rec_size);

/* Returns nonzero (and resets the flag) if new DKSH code was loaded since
 * the last call, so the renderer emits DkInvalidateFlags_Shader. */
int dk_shader_take_code_dirty(DkShaderCache *c);

/* Stats for MC3_PERF. */
void dk_shader_stats(const DkShaderCache *c, uint32_t *loaded, uint32_t *pack_total,
                     uint32_t *missing, uint32_t *code_used, uint32_t *code_cap);

#endif /* NV2A_DK_SHADER_H */
