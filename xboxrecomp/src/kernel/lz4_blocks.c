/*
 * lz4_blocks.c - Transparent reader for rr6-nx .lz4b block-compressed files.
 *
 * Supports:
 *   version 1: LZ4 raw blocks (LZ4 1.10.0, BSD 2-Clause)
 *   version 2: ZXC seekable blocks (ZXC 0.15.0, BSD 3-Clause)
 *
 * All SD/disk reads go through caller-provided `rfn` into malloc'd buffers
 * (never directly into Xbox guest code memory, keeping Horizon IPC safe).
 */
#include "lz4_blocks.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "thirdparty/lz4/lz4.h"
#include "thirdparty/zxc/include/zxc.h"

#define LZ4B_CACHE_SLOTS 16u
#define LZ4B_CACHE_BUDGET (4u * 1024u * 1024u) /* max 4 MiB decompressed block cache per open file */
#define LZ4B_MAX_BLOCK   (16u * 1024u * 1024u)
#define LZ4B_MAX_BLOCKS  (4u * 1024u * 1024u)

static const uint8_t k_magic_head[8] = { 'R', 'X', 'L', 'Z', '4', 'B', 'L', 'K' };
static const uint8_t k_magic_end[8]  = { 'R', 'X', 'L', 'Z', '4', 'E', 'N', 'D' };

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p)
{
    return (uint64_t)read_u32_le(p)
         | ((uint64_t)read_u32_le(p + 4) << 32);
}

typedef struct {
    uint32_t block_idx;
    uint32_t raw_len;
    uint64_t stamp;
    uint8_t *data;
} Lz4bCacheSlot;

struct Lz4bFile {
    int            fd;
    lz4b_read_fn   rfn;
    uint32_t       version;
    uint32_t       block_size;
    uint64_t       raw_size;
    uint32_t       block_count;
    uint64_t      *offsets;     /* byte offset of each block in container */
    uint32_t      *sizes;       /* stored byte size of each block */
    uint8_t       *comp_buf;    /* scratch buffer for reading a compressed block */
    uint32_t       comp_cap;
    zxc_dctx      *zxc_ctx;     /* lazily created when version == 2 */
    size_t         zxc_dst_cap;
    uint8_t       *zxc_dst;     /* scratch buffer when ZXC needs > block_size */
    Lz4bCacheSlot  cache[LZ4B_CACHE_SLOTS];
    uint32_t       cache_cap;
    uint64_t       clock;
    int64_t        pos;
    pthread_mutex_t lock;
};

static ssize_t default_read(int fd, void *buf, size_t len)
{
    return (ssize_t)read(fd, buf,
#ifdef _WIN32
        (unsigned int)len
#else
        len
#endif
    );
}

static ssize_t read_exact(int fd, lz4b_read_fn rfn, uint64_t off, void *buf, size_t len)
{
    size_t done = 0;
    if (lseek(fd, (off_t)off, SEEK_SET) < 0)
        return -1;
    while (done < len) {
        ssize_t n = rfn(fd, (uint8_t *)buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0)
            break;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

static uint32_t block_raw_len(const Lz4bFile *f, uint32_t idx)
{
    uint64_t start = (uint64_t)idx * f->block_size;
    if (start >= f->raw_size) return 0;
    uint64_t rem = f->raw_size - start;
    return rem < f->block_size ? (uint32_t)rem : f->block_size;
}

int lz4b_has_suffix(const char *name)
{
    size_t n;
    if (!name) return 0;
    n = strlen(name);
    if (n < 5) return 0;
    const char *s = name + n - 5;
    return s[0] == '.'
        && (s[1] == 'l' || s[1] == 'L')
        && (s[2] == 'z' || s[2] == 'Z')
        && s[3] == '4'
        && (s[4] == 'b' || s[4] == 'B');
}

int lz4b_peek_raw_size(const char *path, uint64_t *out_raw_size)
{
    uint8_t hdr[LZ4B_HEADER_SIZE];
    int fd;
    ssize_t n;
    if (!path || !out_raw_size) return 0;
    fd = open(path, O_RDONLY
#ifdef _WIN32
        | O_BINARY
#endif
    );
    if (fd < 0) return 0;
    n = read(fd, hdr, sizeof(hdr));
    close(fd);
    if (n != (ssize_t)sizeof(hdr)) return 0;
    if (memcmp(hdr, k_magic_head, 8) != 0) return 0;
    uint32_t ver = read_u32_le(hdr + 8);
    if (ver != LZ4B_VERSION_LZ4 && ver != LZ4B_VERSION_ZXC) return 0;
    uint32_t bsz = read_u32_le(hdr + 12);
    if (bsz == 0 || bsz > LZ4B_MAX_BLOCK) return 0;
    *out_raw_size = read_u64_le(hdr + 16);
    return 1;
}

Lz4bFile *lz4b_open_fd(int fd, uint64_t file_size, lz4b_read_fn rfn)
{
    uint8_t hdr[LZ4B_HEADER_SIZE];
    uint8_t ftr[LZ4B_FOOTER_SIZE];
    uint8_t *raw_idx = NULL;
    Lz4bFile *f = NULL;

    if (!rfn) rfn = default_read;
    if (fd < 0 || file_size < (uint64_t)(LZ4B_HEADER_SIZE + LZ4B_FOOTER_SIZE))
        return NULL;

    if (read_exact(fd, rfn, 0, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr))
        return NULL;
    if (memcmp(hdr, k_magic_head, 8) != 0)
        return NULL;

    uint32_t version     = read_u32_le(hdr + 8);
    uint32_t block_size  = read_u32_le(hdr + 12);
    uint64_t raw_size    = read_u64_le(hdr + 16);
    uint32_t block_count = read_u32_le(hdr + 24);

    if (version != LZ4B_VERSION_LZ4 && version != LZ4B_VERSION_ZXC)
        return NULL;
    if (block_size == 0 || block_size > LZ4B_MAX_BLOCK)
        return NULL;
    if (block_count > LZ4B_MAX_BLOCKS)
        return NULL;
    uint64_t expected_blocks = raw_size == 0 ? 0 : ((raw_size - 1) / block_size) + 1;
    if ((uint64_t)block_count != expected_blocks)
        return NULL;

    if (read_exact(fd, rfn, file_size - LZ4B_FOOTER_SIZE, ftr, sizeof(ftr)) != (ssize_t)sizeof(ftr))
        return NULL;
    if (memcmp(ftr + 8, k_magic_end, 8) != 0)
        return NULL;

    uint64_t index_offset = read_u64_le(ftr);
    uint64_t index_bytes  = (uint64_t)block_count * 4u;
    if (index_offset < LZ4B_HEADER_SIZE ||
        index_offset + index_bytes + LZ4B_FOOTER_SIZE != file_size)
        return NULL;

    f = (Lz4bFile *)calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->fd          = fd;
    f->rfn         = rfn;
    f->version     = version;
    f->block_size  = block_size;
    f->raw_size    = raw_size;
    f->block_count = block_count;
    {
        uint32_t cap = block_size ? (LZ4B_CACHE_BUDGET / block_size) : 4u;
        if (cap < 4u) cap = 4u;
        if (cap > LZ4B_CACHE_SLOTS) cap = LZ4B_CACHE_SLOTS;
        f->cache_cap = cap;
    }
    pthread_mutex_init(&f->lock, NULL);

    for (uint32_t i = 0; i < LZ4B_CACHE_SLOTS; i++)
        f->cache[i].block_idx = UINT32_MAX;

    if (block_count > 0) {
        f->offsets = (uint64_t *)malloc((size_t)block_count * sizeof(uint64_t));
        f->sizes   = (uint32_t *)malloc((size_t)block_count * sizeof(uint32_t));
        raw_idx    = (uint8_t  *)malloc((size_t)index_bytes);
        if (!f->offsets || !f->sizes || !raw_idx)
            goto fail;

        if (read_exact(fd, rfn, index_offset, raw_idx, (size_t)index_bytes) != (ssize_t)index_bytes)
            goto fail;

        uint64_t off = LZ4B_HEADER_SIZE;
        uint32_t max_comp = 0;
        for (uint32_t i = 0; i < block_count; i++) {
            uint32_t sz = read_u32_le(raw_idx + (size_t)i * 4u);
            uint32_t raw_len = block_raw_len(f, i);
            if (sz > raw_len || off + sz > index_offset)
                goto fail;
            f->offsets[i] = off;
            f->sizes[i]   = sz;
            off += sz;
            if (sz > max_comp) max_comp = sz;
        }
        if (off != index_offset)
            goto fail;
        free(raw_idx);
        raw_idx = NULL;

        f->comp_cap = max_comp;
        if (max_comp > 0) {
            f->comp_buf = (uint8_t *)malloc(max_comp);
            if (!f->comp_buf) goto fail;
        }
        if (version == LZ4B_VERSION_ZXC) {
            f->zxc_ctx = zxc_create_dctx();
            if (!f->zxc_ctx) goto fail;
            size_t bound = zxc_decompress_block_bound((size_t)block_size);
            if (bound > (size_t)block_size) {
                f->zxc_dst_cap = bound;
                f->zxc_dst = (uint8_t *)malloc(bound);
                if (!f->zxc_dst) goto fail;
            }
        }
    }

    return f;

fail:
    free(raw_idx);
    lz4b_close(f);
    return NULL;
}

void lz4b_close(Lz4bFile *f)
{
    if (!f) return;
    for (uint32_t i = 0; i < LZ4B_CACHE_SLOTS; i++)
        free(f->cache[i].data);
    if (f->zxc_ctx)
        zxc_free_dctx(f->zxc_ctx);
    free(f->zxc_dst);
    free(f->comp_buf);
    free(f->offsets);
    free(f->sizes);
    pthread_mutex_destroy(&f->lock);
    free(f);
}

uint64_t lz4b_raw_size(const Lz4bFile *f)
{
    return f ? f->raw_size : 0;
}

int64_t lz4b_tell(Lz4bFile *f)
{
    int64_t p;
    if (!f) return -1;
    pthread_mutex_lock(&f->lock);
    p = f->pos;
    pthread_mutex_unlock(&f->lock);
    return p;
}

int64_t lz4b_seek(Lz4bFile *f, int64_t offset, int whence)
{
    int64_t target;
    if (!f) return -1;
    pthread_mutex_lock(&f->lock);
    switch (whence) {
        case SEEK_SET: target = offset; break;
        case SEEK_CUR: target = f->pos + offset; break;
        case SEEK_END: target = (int64_t)f->raw_size + offset; break;
        default:
            pthread_mutex_unlock(&f->lock);
            errno = EINVAL;
            return -1;
    }
    if (target < 0) {
        pthread_mutex_unlock(&f->lock);
        errno = EINVAL;
        return -1;
    }
    f->pos = target;
    pthread_mutex_unlock(&f->lock);
    return target;
}

/* Caller must hold f->lock. */
static const uint8_t *get_block(Lz4bFile *f, uint32_t idx, uint32_t *out_len)
{
    uint32_t victim = 0;
    uint64_t oldest = UINT64_MAX;
    uint32_t raw_len = block_raw_len(f, idx);
    uint32_t stored  = f->sizes[idx];

    for (uint32_t i = 0; i < f->cache_cap; i++) {
        if (f->cache[i].block_idx == idx && f->cache[i].data) {
            f->cache[i].stamp = ++f->clock;
            if (out_len) *out_len = f->cache[i].raw_len;
            return f->cache[i].data;
        }
        if (f->cache[i].block_idx == UINT32_MAX) {
            victim = i;
            oldest = 0;
        } else if (f->cache[i].stamp < oldest) {
            oldest = f->cache[i].stamp;
            victim = i;
        }
    }

    Lz4bCacheSlot *slot = &f->cache[victim];
    if (!slot->data) {
        slot->data = (uint8_t *)malloc(f->block_size);
        if (!slot->data) return NULL;
    }
    slot->block_idx = UINT32_MAX;

    if (stored == raw_len) {
        /* Uncompressed (stored raw) block. */
        if (read_exact(f->fd, f->rfn, f->offsets[idx], slot->data, stored) != (ssize_t)stored)
            return NULL;
    } else {
        if (read_exact(f->fd, f->rfn, f->offsets[idx], f->comp_buf, stored) != (ssize_t)stored)
            return NULL;
        if (f->version == LZ4B_VERSION_LZ4) {
            int got = LZ4_decompress_safe((const char *)f->comp_buf, (char *)slot->data,
                                          (int)stored, (int)raw_len);
            if (got != (int)raw_len) {
                errno = EIO;
                return NULL;
            }
        } else {
            uint8_t *dst = f->zxc_dst ? f->zxc_dst : slot->data;
            size_t cap   = f->zxc_dst ? f->zxc_dst_cap : (size_t)raw_len;
            int64_t got  = zxc_decompress_block(f->zxc_ctx, f->comp_buf, (size_t)stored,
                                                dst, cap);
            if (got != (int64_t)raw_len) {
                errno = EIO;
                return NULL;
            }
            if (dst != slot->data)
                memcpy(slot->data, dst, raw_len);
        }
    }

    slot->block_idx = idx;
    slot->raw_len   = raw_len;
    slot->stamp     = ++f->clock;
    if (out_len) *out_len = raw_len;
    return slot->data;
}

ssize_t lz4b_read(Lz4bFile *f, void *buf, size_t len, int64_t pos)
{
    size_t done = 0;
    uint8_t *dst = (uint8_t *)buf;
    if (!f || !buf) {
        errno = EINVAL;
        return -1;
    }
    pthread_mutex_lock(&f->lock);
    if (pos >= 0)
        f->pos = pos;
    if (f->pos < 0 || (uint64_t)f->pos >= f->raw_size || len == 0) {
        pthread_mutex_unlock(&f->lock);
        return 0;
    }

    uint64_t avail = f->raw_size - (uint64_t)f->pos;
    if (len > avail) len = (size_t)avail;

    while (done < len) {
        uint64_t cur = (uint64_t)f->pos;
        uint32_t idx = (uint32_t)(cur / f->block_size);
        uint32_t off = (uint32_t)(cur % f->block_size);
        uint32_t blk_len = 0;
        const uint8_t *blk = get_block(f, idx, &blk_len);
        if (!blk || off >= blk_len) {
            if (done == 0) {
                pthread_mutex_unlock(&f->lock);
                return -1;
            }
            break;
        }
        size_t take = (size_t)(blk_len - off);
        if (take > len - done) take = len - done;
        memcpy(dst + done, blk + off, take);
        done += take;
        f->pos += (int64_t)take;
    }

    pthread_mutex_unlock(&f->lock);
    return (ssize_t)done;
}
