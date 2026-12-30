/*
 * nv2a_dk.h -- Native Deko3D renderer for the NV2A pushbuffer executor on Switch.
 *
 * Mirrors nv2a_gl.h so src/main.c, src/bink_native.c and game overrides call
 * the same lifecycle, movie-upscale, fill-hold and perf entry points.
 */
#ifndef NV2A_DK_H
#define NV2A_DK_H

#include <stddef.h>
#include <stdint.h>

void nv2a_dk_install(void);

uint32_t nv2a_dk_frame_count(void);
void     nv2a_dk_queue_stats(double secs, int *dk_idle_pct, int *exec_wait_pct);
void     nv2a_dk_prof_stats(double secs, char *out, size_t n);

void nv2a_dk_prewarm_start(void);
void nv2a_dk_fill_hold(int delta);
void nv2a_dk_fill_freeze(int delta);
void nv2a_dk_note_flip_vblanks(uint32_t delta_vb);

void nv2a_dk_movie_frame(uint32_t va, uint32_t w, uint32_t h,
                         const uint8_t *y, int ys, const uint8_t *u, int us,
                         const uint8_t *v, int vs, const float m[12], float alpha);
void nv2a_dk_movie_end(uint32_t va);
int  nv2a_dk_movie_shown(uint32_t va);

#endif /* NV2A_DK_H */
