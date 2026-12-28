/*
 * dk_shader.c -- DKPK loader, code-block sub-allocator, and DkShader cache.
 *
 * Strictly obeys Deko3D rules:
 *   - DKSH binaries only (no runtime GLSL/SPIR-V compile)
 *   - Code allocations aligned to DK_SHADER_CODE_ALIGNMENT (0x100)
 *   - Last DK_SHADER_CODE_UNUSABLE_SIZE (0x400 = 1 KiB) never touched
 *   - Missing keys are logged once, appended to progcache_missing.bin, and
 *     drawn with fixed:vs_fallback / fixed:fs_fallback
 */
#include "dk_shader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* DkshHeader layout (from devkitPro deko3d / uam). */
typedef struct {
    uint32_t magic;       /* 0x48534B44 = "DKSH" */
    uint32_t header_sz;
    uint32_t control_sz;
    uint32_t code_sz;
    uint32_t programs_off;
    uint32_t num_programs;
} DkshHdr;

#define DKSH_MAGIC 0x48534B44u

typedef struct {
    uint64_t key;
    uint32_t stage;
    uint32_t dksh_offset;
    uint32_t dksh_size;
    uint8_t  loaded;
    uint8_t  failed;
    DkShader shader;
} DkShaderSlot;

struct DkShaderCache {
    DkMemBlock    code_mem;
    uint8_t      *code_cpu;
    uint32_t      code_cap;   /* usable bytes (total - DK_SHADER_CODE_UNUSABLE_SIZE) */
    uint32_t      code_off;

    uint8_t      *pack_data;
    size_t        pack_size;

    DkShaderSlot *slots;
    uint32_t      slot_cap;   /* power of 2 */
    uint32_t      entry_count;
    uint32_t      loaded_count;
    int           code_dirty;

    uint64_t     *miss_keys;
    uint32_t      miss_count;
    uint32_t      miss_cap;
    char          missing_path[512];

    const DkShader *fb_vs;
    const DkShader *fb_fs;
};

static uint32_t align_up_u32(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static uint32_t next_pow2(uint32_t n)
{
    uint32_t p = 64u;
    while (p < n)
        p <<= 1;
    return p;
}

static uint32_t slot_hash(uint64_t key, uint32_t stage)
{
    uint64_t h = key ^ ((uint64_t)stage * 0x9E3779B97F4A7C15ull);
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return (uint32_t)h;
}

static DkShaderSlot *find_slot(DkShaderCache *c, uint64_t key, uint32_t stage)
{
    uint32_t mask, idx, i;
    if (!c || !c->slot_cap)
        return NULL;
    mask = c->slot_cap - 1u;
    idx = slot_hash(key, stage) & mask;
    for (i = 0; i < c->slot_cap; i++) {
        DkShaderSlot *s = &c->slots[(idx + i) & mask];
        if (s->dksh_size == 0)
            return NULL;
        if (s->key == key && s->stage == stage)
            return s;
    }
    return NULL;
}

static void insert_slot(DkShaderCache *c, const DkPackEntry *e)
{
    uint32_t mask = c->slot_cap - 1u;
    uint32_t idx = slot_hash(e->key, e->stage) & mask;
    uint32_t i;
    for (i = 0; i < c->slot_cap; i++) {
        DkShaderSlot *s = &c->slots[(idx + i) & mask];
        if (s->dksh_size == 0) {
            s->key = e->key;
            s->stage = e->stage;
            s->dksh_offset = e->dksh_offset;
            s->dksh_size = e->dksh_size;
            return;
        }
    }
}

static int load_slot_dksh(DkShaderCache *c, DkShaderSlot *s)
{
    const uint8_t *mod;
    DkshHdr hdr;
    uint32_t code_src_off, off, code_end;
    DkShaderMaker maker;

    if (s->loaded)
        return 1;
    if (s->failed || !c->pack_data)
        return 0;
    if ((size_t)s->dksh_offset + sizeof(hdr) > c->pack_size ||
        (size_t)s->dksh_offset + s->dksh_size > c->pack_size) {
        s->failed = 1;
        fprintf(stderr, "  [DK] shader out of bounds key=0x%016llx\n",
                (unsigned long long)s->key);
        return 0;
    }

    mod = c->pack_data + s->dksh_offset;
    memcpy(&hdr, mod, sizeof(hdr));
    if (hdr.magic != DKSH_MAGIC || hdr.code_sz == 0 ||
        hdr.control_sz > s->dksh_size || hdr.code_sz > s->dksh_size) {
        s->failed = 1;
        fprintf(stderr, "  [DK] invalid DKSH module key=0x%016llx magic=0x%08x\n",
                (unsigned long long)s->key, hdr.magic);
        return 0;
    }

    code_src_off = hdr.control_sz;
    if ((size_t)code_src_off + hdr.code_sz > s->dksh_size) {
        s->failed = 1;
        return 0;
    }

    off = align_up_u32(c->code_off, DK_SHADER_CODE_ALIGNMENT);
    code_end = off + hdr.code_sz;
    if (code_end > c->code_cap) {
        s->failed = 1;
        fprintf(stderr, "  [DK] code MemBlock full (%u/%u bytes) loading key=0x%016llx\n",
                off, c->code_cap, (unsigned long long)s->key);
        return 0;
    }

    memcpy(c->code_cpu + off, mod + code_src_off, hdr.code_sz);
    dkMemBlockFlushCpuCache(c->code_mem, off, hdr.code_sz);
    c->code_off = code_end;

    dkShaderMakerDefaults(&maker, c->code_mem, off);
    maker.control = mod;
    maker.programId = 0;
    dkShaderInitialize(&s->shader, &maker);
    if (!dkShaderIsValid(&s->shader)) {
        s->failed = 1;
        fprintf(stderr, "  [DK] dkShaderInitialize failed key=0x%016llx\n",
                (unsigned long long)s->key);
        return 0;
    }
    s->loaded = 1;
    c->loaded_count++;
    c->code_dirty = 1;
    return 1;
}

int dk_shader_cache_init(DkShaderCache **out, DkMemBlock code_mem,
                         const char *pack_path, const char *missing_log_path)
{
    DkShaderCache *c;
    FILE *f;
    long sz;
    DkPackHeader hdr;
    uint32_t i;

    *out = NULL;
    c = (DkShaderCache *)calloc(1, sizeof(*c));
    if (!c)
        return 0;

    c->code_mem = code_mem;
    c->code_cpu = (uint8_t *)dkMemBlockGetCpuAddr(code_mem);
    {
        uint32_t total = dkMemBlockGetSize(code_mem);
        c->code_cap = total > DK_SHADER_CODE_UNUSABLE_SIZE
                    ? total - DK_SHADER_CODE_UNUSABLE_SIZE : 0;
    }
    if (missing_log_path)
        snprintf(c->missing_path, sizeof(c->missing_path), "%s", missing_log_path);

    if (!pack_path || !*pack_path) {
        fprintf(stderr, "  [DK] no shader pack path configured\n");
        *out = c;
        return 1;
    }

    f = fopen(pack_path, "rb");
    if (!f) {
        fprintf(stderr, "  [DK] shader pack not found: %s (all draws will log missing)\n",
                pack_path);
        *out = c;
        return 1;
    }

    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < (long)sizeof(hdr)) {
        fclose(f);
        fprintf(stderr, "  [DK] shader pack too small: %s\n", pack_path);
        *out = c;
        return 1;
    }

    c->pack_data = (uint8_t *)malloc((size_t)sz);
    if (!c->pack_data || fread(c->pack_data, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(c->pack_data);
        c->pack_data = NULL;
        fprintf(stderr, "  [DK] failed to read shader pack: %s\n", pack_path);
        *out = c;
        return 1;
    }
    fclose(f);
    c->pack_size = (size_t)sz;

    memcpy(&hdr, c->pack_data, sizeof(hdr));
    if (hdr.magic != DK_PACK_MAGIC || hdr.version != DK_PACK_VERSION) {
        fprintf(stderr, "  [DK] bad shader pack header magic=0x%08x ver=%u\n",
                hdr.magic, hdr.version);
        free(c->pack_data);
        c->pack_data = NULL;
        c->pack_size = 0;
        *out = c;
        return 1;
    }

    if (hdr.entry_count > 0 &&
        (size_t)hdr.table_offset + (size_t)hdr.entry_count * sizeof(DkPackEntry) <= c->pack_size) {
        const DkPackEntry *tbl = (const DkPackEntry *)(c->pack_data + hdr.table_offset);
        c->slot_cap = next_pow2(hdr.entry_count * 2u);
        c->slots = (DkShaderSlot *)calloc(c->slot_cap, sizeof(*c->slots));
        if (c->slots) {
            for (i = 0; i < hdr.entry_count; i++) {
                if (tbl[i].dksh_size > 0)
                    insert_slot(c, &tbl[i]);
            }
            c->entry_count = hdr.entry_count;
        }
    }

    c->fb_vs = dk_shader_fixed(c, DK_SH_VS_FALLBACK, DK_STAGE_VERTEX);
    c->fb_fs = dk_shader_fixed(c, DK_SH_FS_FALLBACK, DK_STAGE_FRAGMENT);

    fprintf(stderr, "  [DK] loaded shader pack %s: %u modules (%.1f KiB), fallbacks=%d/%d\n",
            pack_path, c->entry_count, (double)c->pack_size / 1024.0,
            c->fb_vs != NULL, c->fb_fs != NULL);
    *out = c;
    return 1;
}

void dk_shader_cache_destroy(DkShaderCache *c)
{
    if (!c)
        return;
    free(c->pack_data);
    free(c->slots);
    free(c->miss_keys);
    free(c);
}

const DkShader *dk_shader_get(DkShaderCache *c, uint64_t key, uint32_t stage)
{
    DkShaderSlot *s = find_slot(c, key, stage);
    if (!s)
        return NULL;
    if (!load_slot_dksh(c, s))
        return NULL;
    return &s->shader;
}

const DkShader *dk_shader_fixed(DkShaderCache *c, const char *name, uint32_t stage)
{
    return dk_shader_get(c, dk_fixed_key(name), stage);
}

const DkShader *dk_shader_fallback_vs(DkShaderCache *c)
{
    return c ? c->fb_vs : NULL;
}

const DkShader *dk_shader_fallback_fs(DkShaderCache *c)
{
    return c ? c->fb_fs : NULL;
}

void dk_shader_note_missing(DkShaderCache *c, uint64_t key, uint32_t stage,
                            const void *prog_rec, size_t prog_rec_size)
{
    uint32_t i;
    if (!c)
        return;
    for (i = 0; i < c->miss_count; i++) {
        if (c->miss_keys[i] == (key ^ ((uint64_t)stage << 56)))
            return;
    }
    if (c->miss_count == c->miss_cap) {
        uint32_t nc = c->miss_cap ? c->miss_cap * 2u : 128u;
        uint64_t *na = (uint64_t *)realloc(c->miss_keys, nc * sizeof(*na));
        if (!na)
            return;
        c->miss_keys = na;
        c->miss_cap = nc;
    }
    c->miss_keys[c->miss_count++] = key ^ ((uint64_t)stage << 56);
    fprintf(stderr, "  [DK] MISSING SHADER key=0x%016llx stage=%s (total missing: %u)\n",
            (unsigned long long)key, stage == DK_STAGE_VERTEX ? "VS" : "FS", c->miss_count);
    if (prog_rec && prog_rec_size > 0 && c->missing_path[0]) {
        FILE *f = fopen(c->missing_path, "ab");
        if (f) {
            fwrite(prog_rec, 1, prog_rec_size, f);
            fclose(f);
        }
    }
}

int dk_shader_take_code_dirty(DkShaderCache *c)
{
    int d;
    if (!c)
        return 0;
    d = c->code_dirty;
    c->code_dirty = 0;
    return d;
}

void dk_shader_stats(const DkShaderCache *c, uint32_t *loaded, uint32_t *pack_total,
                     uint32_t *missing, uint32_t *code_used, uint32_t *code_cap)
{
    if (!c) {
        if (loaded) *loaded = 0;
        if (pack_total) *pack_total = 0;
        if (missing) *missing = 0;
        if (code_used) *code_used = 0;
        if (code_cap) *code_cap = 0;
        return;
    }
    if (loaded) *loaded = c->loaded_count;
    if (pack_total) *pack_total = c->entry_count;
    if (missing) *missing = c->miss_count;
    if (code_used) *code_used = c->code_off;
    if (code_cap) *code_cap = c->code_cap;
}
