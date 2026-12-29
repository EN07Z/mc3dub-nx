/*
 * zxc_nx_compat.h - Force-included when building ZXC 0.15.0 for Nintendo Switch.
 * devkitA64 newlib provides memalign(), not posix_memalign().
 */
#ifndef XBOXRECOMP_ZXC_NX_COMPAT_H
#define XBOXRECOMP_ZXC_NX_COMPAT_H

#include <malloc.h>
#include <stdlib.h>

#define ZXC_ALIGNED_MALLOC(size, alignment) memalign((alignment), (size))
#define ZXC_ALIGNED_FREE(ptr)               free(ptr)

#endif
