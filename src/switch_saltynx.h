/*
 * switch_saltynx.h -- SaltyNX overlay & ReverseNX-RT support for Switch (.nro).
 *
 * C11 port of StevensND/nfsmw-nx extras/saltynx-template (GPL-3.0).
 * Credits: MasaGratoR (SaltyNX, Status-Monitor-Overlay, ReverseNX-RT),
 *          StevensND (nfsmw-nx homebrew template & docs/console-overlays.md).
 */
#ifndef SWITCH_SALTYNX_H
#define SWITCH_SALTYNX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Graphics API reported in NxFpsSharedBlock:
 *   0 unknown (hides RES row in Status-Monitor-Overlay),
 *   1 NVN, 2 OpenGL, 3 Vulkan.
 * Deko3D is Switch's native Maxwell API; report 1 so RES stays enabled. */
#define SALTYNX_API 1u

/* Connect to SaltyNX once, map its shared page, and locate/create the SPF and
 * NXRT blocks. Harmless no-op when SaltyNX is not installed. Safe to retry. */
void saltynx_init(void);

/* Call once per second from any thread with the presented frame rate, rolling
 * average, output resolution, and cumulative frame counter. */
void saltynx_update(double fps_last_second, double fps_average,
                    uint32_t width, uint32_t height, uint64_t frames);

/* Call on every presented frame (right after dkQueuePresentImage). Writes ~25 B
 * to already-mapped shared memory; no syscalls. */
void saltynx_heartbeat(uint32_t width, uint32_t height);

/* Enable or disable publishing (on by default; RECOMP_SALTYNX=0 turns off). */
void saltynx_set_enabled(int enabled);

/* Return the docked mode to obey: ReverseNX-RT override when active, else
 * `real_docked` (appletGetOperationMode() == AppletOperationMode_Console). */
int saltynx_is_docked(int real_docked);

typedef struct {
    int present;
    int docked;
    int controlled_by_system;
    int game_asked;
} SaltyNxReverseState;

SaltyNxReverseState saltynx_get_reverse_state(void);

#ifdef __cplusplus
}
#endif

#endif /* SWITCH_SALTYNX_H */
