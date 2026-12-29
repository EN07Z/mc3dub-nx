/*
 * lz4_blocks.h - Transparent reader for block-compressed game files (.lz4b).
 *
 * Container format matches rr6-nx / rr6-nx-installer (little-endian):
 *   header, 32 bytes:  "RXLZ4BLK", u32 version (1: LZ4, 2: ZXC),
 *                      u32 block_size, u64 raw_size, u32 block_count, u32 0
 *   blocks:            block_count compressed (or raw if stored_size == block_len)
 *                      blocks back to back
 *   index:             u32[block_count] stored size of each block
 *   footer, 16 bytes:  u64 index_offset, "RXLZ4END"
 */
#ifndef XBOXRECOMP_LZ4_BLOCKS_H
#define XBOXRECOMP_LZ4_BLOCKS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LZ4B_SUFFIX      ".lz4b"
#define LZ4B_HEADER_SIZE 32u
#define LZ4B_FOOTER_SIZE 16u
#define LZ4B_VERSION_LZ4 1u
#define LZ4B_VERSION_ZXC 2u

typedef struct Lz4bFile Lz4bFile;

/* Optional low-level read helper (used on Switch to route through aligned .bss bounce). */
typedef ssize_t (*lz4b_read_fn)(int fd, void *buf, size_t len);

/*
 * Open an already-opened fd as an .lz4b container.
 * Caller retains ownership of `fd` (close it after calling lz4b_close()).
 * Returns NULL if the file is not a valid .lz4b container or allocation fails.
 */
Lz4bFile *lz4b_open_fd(int fd, uint64_t file_size, lz4b_read_fn rfn);
void      lz4b_close(Lz4bFile *f);

uint64_t  lz4b_raw_size(const Lz4bFile *f);
int64_t   lz4b_tell(Lz4bFile *f);
int64_t   lz4b_seek(Lz4bFile *f, int64_t offset, int whence);

/* Read up to `len` uncompressed bytes. If `pos >= 0`, seeks to `pos` first (and updates cursor). */
ssize_t   lz4b_read(Lz4bFile *f, void *buf, size_t len, int64_t pos);

/* Validate the 32-byte header of `path` and return its original uncompressed size. */
int       lz4b_peek_raw_size(const char *path, uint64_t *out_raw_size);

/* Case-insensitive check for trailing ".lz4b". */
int       lz4b_has_suffix(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* XBOXRECOMP_LZ4_BLOCKS_H */
