# Midnight Club 3: DUB Edition Remix — Native Deko3D Renderer Notes

Notes for replacing the Nintendo Switch OpenGL renderer (`nv2a_gl`, Mesa/Nouveau + EGL/SDL2) with a native **Deko3D C API** renderer (`nv2a_dk`) using precompiled **DKSH Maxwell** shaders built offline with `uam`.

## Credits & Licences

- **Renut / masterspike52** — the ultimate base and native Deko3D Switch renderer architecture reference (`renut-nx`, `docs/deko3d-native-renderer-kit.md`, `plume_deko3d*`).
- **MasaGratoR** — SaltyNX, Status-Monitor-Overlay, and ReverseNX-RT shared-memory interface and confirmation of single-shot IPC handshake.
- **StevensND / nfsmw-nx** — SaltyNX homebrew template (`extras/saltynx-template/`, GPL-3.0) and `docs/console-overlays.md`.
- **ip-xc / thug2-nx**, **SantiBros / SpiderMan2-2004-NX**, **nx-mod / haloce-nx** — reference Deko3D Switch ports (barriers, `DK_CMD_SLACK`, `dk_fix_tile_size`, `cbAddMem`, pre-alloc logging).
- **EN07Z / mc3dub-nx** — base Midnight Club 3: DUB Edition & Remix static recompilation port (MIT).
- **sp00nznet / xboxrecomp** — vendored Xbox static recompilation toolkit & NV2A pushbuffer executor.
- **antoxa2584x / nfsu2-sw** — Switch platform layer inspiration.
- **devkitPro / fincs** — Deko3D C API (`deko3d.h`, `libdeko3d.a`, zlib-style licence) and `uam` Maxwell shader compiler (zlib / MIT / MPL-2.0).
- **UnleashedRecomp / MarathonRecomp** — GPL-3.0 reference lineage cited by Renut. Where GPL-3.0 source conventions or tools apply, preserve GPL-3.0 attribution.

## Environment Notes (Deviations Observed)

1. `C:\Users\Aykhan\Documents\recomps\base-mc3dub` did not exist initially; created a clean read-only snapshot from the fresh `EN07Z/mc3dub-nx` checkout before re-initializing `mc3dub-nx` as a new local git repo without upstream history.
2. `C:\Users\Aykhan\Documents\recomps\ryu-data\katamari` did not exist; seeded `ryu-data\mc3dub` from `ryu-data\itc` (`system/`, `bis/system/`, `Config.json` — no `sdcard/`).
3. Disc dump in `C:\Users\Aykhan\Documents\recomps\mc3dub\game` is **Midnight Club 3 - DUB Edition Remix (Europe) (En,Fr,De,Es,It).iso** (7.8 GB Redump). Extracted outside the repo to `C:\Users\Aykhan\Documents\recomps\mc3dub\game-remix-eur` (4.6 GB, 908 files).
4. Git identity for local commits: `EN07Z <72707113+EN07Z@users.noreply.github.com>` (matching sibling repos `grid-nx` and `juiced2-nx`).
5. `deko3d.h`, `libdeko3d.a`, `libdeko3dd.a` live directly in `C:\devkitPro\libnx\{include,lib}`. `uam.exe` 1.1.0 is at `C:\devkitPro\tools\bin\uam.exe`.
6. No downloads performed during this task; zero system/firewall changes; zero `git push`.

## Deko3D Architecture (`xboxrecomp/src/nv2a_dk/`)

### Hard Deko3D Rules Followed

- **C API only** (`<deko3d.h>`).
- **Precompiled DKSH Maxwell shaders only** — zero runtime GLSL or SPIR-V compilation. Offline PC tool (`tools/dk_shaders.py`) compiles fixed-pass and game shaders via `uam.exe` into `mc3dub.dkpk`.
- **UBO alignment**: 256 bytes (`DK_UNIFORM_BUF_ALIGNMENT = 0x100`).
- **Descriptor sets**: image & sampler descriptors live in GPU-visible `DkMemBlock` (`CpuUncached | GpuCached`), 32-byte aligned (`DK_IMAGE_DESCRIPTOR_ALIGNMENT`, `DK_SAMPLER_DESCRIPTOR_ALIGNMENT`).
- **Large `DkMemBlock` allocations**: dedicated pools for code, descriptors, command buffers, streaming/upload ring, and GPU images.
- **Shader code block**: last 1 KiB (`DK_SHADER_CODE_UNUSABLE_SIZE = 0x400`) is never allocated.
- **Explicit bindings**: every shader binds its own `DkBufExtents` uniform buffers, `DkResHandle` textures, and samplers explicitly. No default uniforms, no shader linking.
- **Small per-draw data**: per-draw UBOs (`vsu`, `fsu`, `vsc`, `fix`) stream from the 256-byte-aligned triple-buffered `upload` ring (eliminating inline `dkCmdBufPushConstants` GPU WFI stalls; command buffer peak dropped 23.6× from 4544 KiB to 192–256 KiB), with `dkCmdBufPushConstants` kept only as an emergency fallback if the ring fills.
- **Formats**: `DkImageFormat_RGBA8_Unorm` / `BGRA8_Unorm`, `DkImageFormat_Z24S8`, `DkImageFormat_RGBA_BC1` / `BC2` / `BC3`.
- **Y-origin**: device configured with `DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft` so guest top-first render targets need no flip when sampled; swapchain present flips Y explicitly in the present shader.
- **Zero Mesa/EGL/GL/drm_nouveau linking on Switch**: `SDL2::SDL2` link interface has `EGL|GLES|glapi|drm_nouveau|^GL$|OpenGL` stripped; `switch_egl_stubs.c` satisfies SDL2's unused video driver references.

### Fixed-Pass Shaders (all compiled into `mc3dub.dkpk`)

| Name | Stage | Purpose |
|---|---|---|
| `fixed:vs_fullscreen` | VS | 3-vertex fullscreen triangle from `gl_VertexID` (no VBO) |
| `fixed:fs_color_to_depth` | FS | MC3 headlights: decode `A8R8G8B8` colour target into `gl_FragDepth` |
| `fixed:fs_zconv` | FS | MC3 motion blur: pack depth buffer into `ARGB`/`ABGR` colour texture |
| `fixed:fs_movie_yuv` | FS | Catmull-Rom 4x4 Y + bilinear U/V -> RGB + constant alpha |
| `fixed:fs_ui_scale` | FS | Catmull-Rom 4x4 premultiplied UI art upscale |
| `fixed:fs_present_fxaa` | FS | FXAA 3.11 + CAS sharpen + 4:3-to-16:9 fill + swapchain Y-flip |
| `fixed:fs_fill_steady` | FS | 1x1 black-band hysteresis pass (`RECOMP_GL_FILL_STEADY`) |
| `fixed:fs_touchpad` | FS | On-screen touchpad overlay blit |
| `fixed:fs_placeholder` | FS | Loading placeholder / solid quad |
| `fixed:vs_fallback` | VS | Generic fallback vertex shader when a game key is missing |
| `fixed:fs_fallback` | FS | Generic fallback fragment shader (hardware-safe `t0 * vD0` textured diffuse + logs missing key to `progcache_missing.bin`) |

- **Game shader keying (`DKPK` v1, dual-variant Early-Z)**:
  - Each `ProgRec` fragment program is compiled offline by `tools/dk_emit.c` + `uam` into **two** DKSH modules:
    1. Fast **Early-Z** variant (`dk_game_fs_key`, tag `"game:fs:"`) with `layout(early_fragment_tests) in;` and zero `discard` / `u_alpha_func` / `u_sgn` branches — selected at runtime whenever alpha-test (`r[0x300/4] && r[0x33C/4] != 0x207u`) and signed-blend (`0xF005`/`0xF006`) are inactive (~70–78% of all 3D racing draws), restoring Tegra X1 Maxwell Early-Z + Zcull.
    2. Full **alpha-test / signed-blend** variant (`dk_game_fs_atest_key`, tag `"game:fs:at:"`) — selected only when alpha-test or signed-blend is actually active.
  - Any missing shader key logs `[DK] MISSING SHADER ...` once, appends the `ProgRec` to `progcache_missing.bin` on SD for offline recompilation, and draws with `fixed:vs_fallback` / `fixed:fs_fallback`.
- **Default resolution & live mode switching**:
  - Defaults to **720p handheld** (`1280x720` swapchain, `scale=1.5` → `1365x720` square-pixel RT) and **1080p docked** (`1920x1080` swapchain, `scale=2.25` → `2048x1080` square-pixel RT), automatically reacting to live dock/undock and ReverseNX-RT (`saltynx_is_docked()`). Override with `RECOMP_GL_SCALE=<val>` (`auto` = default).
- **Maxwell GPU & pipeline overlap**:
  - Enables Maxwell on-chip **Tiled Cache** (`DkTiledCacheOp_Enable`, `RECOMP_DK_TILED_CACHE=1`), hardware **`Z24S8` compression** (`DkImageFlags_HwCompression`, `RECOMP_DK_Z_COMPRESS=1`) with explicit `dkCmdBufResolveDepthValues()` before `zconv_pass`, full-screen swapchain **`dkCmdBufDiscardColor()`** instead of a wasted 8.3 MB clear, deduplicated **FXAA** cardinal taps (`fs_present_fxaa`), **mid-frame GPU command submission** every 256 draws (`cmdbuf_flush_midframe()`), and a **pre-vblank `Nv2aBackend::flush()`** hook in `nv2a_pb_exec.c` so the GPU renders concurrently while the CPU waits on vblank.

## Files

- `xboxrecomp/src/nv2a_dk/dk_pack.h` — `DKPK` binary pack header, key hashing, UBO struct definitions.
- `xboxrecomp/src/nv2a_dk/nv2a_dk.h` — Public renderer API mirroring `nv2a_gl.h`.
- `xboxrecomp/src/nv2a_dk/dk_shader.h`, `dk_shader.c` — Pack loader, code block allocator, `DkShader` table, fallback & missing-key logger.
- `xboxrecomp/src/nv2a_dk/dk_state.h`, `dk_state.c` — NV2A enum -> Deko3D state & vertex attrib translators.
- `xboxrecomp/src/nv2a_dk/dk_tex.h`, `dk_tex.c` — Texture cache, content hashing, DXT/cubemap/mipmap upload, descriptor allocator, HD pack hooks.
- `xboxrecomp/src/nv2a_dk/dk_surf.h`, `dk_surf.c` — Render target & per-zeta `Z24S8` depth cache, render scale/square pixels, `color_to_depth`, `zconv`, 2D blits.
- `xboxrecomp/src/nv2a_dk/nv2a_dk.c` — Device, queue, swapchain, fences, command buffers, threaded queue, `Nv2aBackend`, fixed-pass draws, present, frame dumps, perf counters.
- `xboxrecomp/src/nv2a_dk/switch_egl_stubs.c` — Stubs for SDL2's unused EGL video driver references.
- `xboxrecomp/src/nv2a_dk/CMakeLists.txt` — Static lib linking `deko3d`, `nx`, `m` (zero Mesa/EGL/GL/drm_nouveau).
- `tools/dk_shaders.py` — Offline PC tool converting `progcache.bin` / dumped GLSL + all fixed-pass shaders via `uam` into `mc3dub.dkpk`.
- `tools/dk_emit.c` — Tiny host helper linking `gl_vsh.c` and `gl_psh.c` to emit GLSL for `ProgRec` entries inside `tools/dk_shaders.py`.

## Reference Deko3D Ports Studied (2026-12-28)

Studied three original Xbox → Nintendo Switch Deko3D ports:
- **[SantiBros/SpiderMan2-2004-NX](https://github.com/SantiBros/SpiderMan2-2004-NX)** (`gl/dk_gl.cpp`, `gl/dk_glsl.cpp`):
  - Adopted concurrent copy/2D-vs-3D barrier model: `DkTiledCacheOp_Flush` before `DkBarrier_Full`, separate `pending_render` / `pending_transfer` / `new_descs` / `new_code` invalidation tracking (`emit_barrier()`, `sync_gpu_caches()`).
- **[ip-xc/thug2-nx](https://github.com/ip-xc/thug2-nx)** (`switch/dk_core.{h,cpp}`, `third_party/uam/PATCHES.md`):
  - Adopted `DK_CMD_SLACK = 256` at the end of every command buffer slice (workaround for `deko3d` 0.5.0 `dkCmdBufBindVtxBuffers` reserving 5 words/buf and writing 6).
  - Adopted `dk_cmd_add_mem` (`cbAddMem` overflow callback allocating 1 MiB overflow blocks when a heavy frame exceeds its 4 MiB slice).
  - Adopted `dk_fix_tile_size()` (`FixTileSize` from SwitchWakerHD): corrects `deko3d` 0.5.0 block-linear tile-height mismatch on 6–8 GOB-row images (important for DXT textures and surfaces).
  - Adopted `dkSwapchainAcquireImage` + `dkQueueWaitFence` and `dkQueueIsInErrorState` checks before submit/acquire/present.
  - **Known `uam` 1.1.0 hardware diagnostic** (`third_party/uam/PATCHES.md` patches 6–8, `devkitPro/uam#7`): stock `uam` 1.1.0 enables Maxwell dual-issue scheduling and can emit stall 1 instead of stall 2 at block boundaries, causing flickering 4×8-pixel specks on sunlit/torch fragments on real Switch hardware, and has uninitialized `sched` heap state across multi-shader in-process compiles. Offline per-file `uam.exe` invocation avoids the multi-compile heap issue; if 4×8-pixel specks ever appear on hardware, rebuild with patched `uam` (patches 7 & 8).
- **[nx-mod/haloce-nx](https://github.com/nx-mod/haloce-nx)** (`port/switch/DEKO3D.md`):
  - Adopted log-and-flush before every `dkMemBlockCreate` (`deko3d` calls `diagAbortWithResult(0x367)` even in release builds on allocation failure).
  - Noted `deko3d` keeps GPU state across command lists (viewport/scissor always explicitly set per pass) and flushes GPU L2/tex/shader/desc caches on queue flush (`Queue::postSubmitFlush`).
  - Noted in-place alias memory + `armDCacheClean` pattern as a future optimisation if we ever eliminate vertex staging copies.

## Release Build Location

All release builds go under `C:\Users\Aykhan\Documents\recomps\mc3dub\build\<release-folder>\`:
- `build\r1-deko3d\` — initial native Deko3D NRO + 15-module `mc3dub.dkpk`
- `build\r2-deko3d-hardened\` — hardened Deko3D build with reference-port fixes
- `build\r3-deko3d-fix\` — fixes black screen on Ryujinx (`NV097` offsets, `u_alpha_ref`, 37.5 MiB/s `img_pool` leak, `DkCopyBuf::rowLength` bytes bug, `fmt=0x1E` movie alpha, CAS sharpen formula, Y-orientation) + real-Switch crash guards (`debug\mcdub3remix-nx-eur.elf` included)
- `build\r4-deko3d-playable\` — **87-module `mc3dub.dkpk` (189.8 KiB)** + post-intro 3D rendering fixes (surface VA aliasing, `last_surf` screen-size guard, `rt_scale()` + RT barrier, `SET_SURFACE_CLIP` scissor, paletted `0x0B` decode, `stride=0` constant attrs, interleaved-VBO sharing, `vtx_epoch` cache, 96 MiB upload ring -> **`drop=0`**) + `debug\mcdub3remix-nx-eur.elf`
- `build\r5-deko3d-saltynx\` — **111-module `mc3dub.dkpk` (244.8 KiB)** + **SaltyNX overlay support** (`src/switch_saltynx.{h,c}`, GPL-3.0) + **true `OriginUpperLeft`** + `nwindowSetTransform(0)` + non-compressed swapchain + `RECOMP_DK_FLIP_Y=1` emergency toggle + **36 MiB `cmd_mem`** + `vsc` constant cache + coalescing free-list `DkImgPool` with deferred frees + `DK_MAX_SURFS=64` + `dk_surf_find_{color,depth}_by_va()` + `dk_clear()` R/G/B/A mask fix + `g_mv_lock` thread safety + `debug\mcdub3remix-nx-eur.elf`
- `build\r6-deko3d-opt\` — **112-module `mc3dub.dkpk` (247.2 KiB)** + **minimap / `SET_CLEAR_RECT` / surface-sizing fix** + **pink `L`-button shader (`0xf9204b19a67c999d`) compiled** + **graceful textured `fs_fallback`** + **6-face static & dynamic reflection cubemaps + native 2D mipmaps + filter/sampler/depth fixes** + **major CPU optimizations** (unified table-driven pushbuffer executor `nv2a_pb_exec_run`, `NV2A_BACKEND_NO_CULL`, `NV2A_BACKEND_NO_TRIVIAL_IDX`, streaming ring UBOs, O(1) texture/sampler/shader/state/vertex caches, dynamic-texture decay, 64-point 64-bit static hash, `recomp_spin_wake` fix -> **`nv2a_ack_thread` 94–100% → 27–29%**, pushbuffer walk **21–44 ms/f → 3.1–4.5 ms/f**, `cmd` **4544K → 192–256K**) + `debug\mcdub3remix-nx-eur.elf`
- `build\r7-deko3d-res-opt\` — **197-module `mc3dub.dkpk` (348.5 KiB, dual Early-Z + alpha-test variants)** + **default 720p handheld (`1280x720`, `scale=1.5`) & 1080p docked (`1920x1080`, `scale=2.25`)** with live dock/undock + ReverseNX-RT reconfiguration + **RenderDoc-verified minimap thin square border fix** (`to_stored_ceil()` for `SET_CLEAR_RECT` / `SURFACE_CLIP` + `±1 px` alpha-only clear margin) + **Maxwell Early-Z + Tiled Cache + `Z24S8` `HwCompression`/`ResolveDepthValues` + FXAA tap dedup + `DiscardColor` + mid-frame GPU flush + pre-vblank `Nv2aBackend::flush()` overlap + GIL uncontended `WakeAll` & QPC/mutex elimination** + `debug\mcdub3remix-nx-eur.elf`

## Known Open Items / Console Checks

- `r7-deko3d-res-opt` verified visually in Ryujinx in both **1080p docked** (`r21_1080p_opt`, `1920x1080`, `scale=2.25(auto)`, `2048x1080` RTs, `pool=107 MiB/192 MiB`) and **720p handheld** (`r22_720p_opt`, `1280x720`, `scale=1.5(auto)`, `1365x720` RTs, `pool=65 MiB/192 MiB`) across full San Diego race + all buttons: **zero thin square borders** around the minimap (verified at 3× zoom in both modes), **70–78% of 3D draws on Early-Z shaders**, **`m=0` missing shaders (`112/197`)**, zero Mesa/EGL/GL/`drm_nouveau` linkage.
- Test `r7-deko3d-res-opt` on real Switch hardware in both **handheld (720p)** and **docked (1080p)** modes (plus live dock/undock & ReverseNX-RT; copy BOTH `mcdub3remix-nx-eur.nro` AND the new 197-module `shaders/mc3dub.dkpk`); measure real console FPS, CPU, and GPU usage via SaltyNX Status Monitor Overlay (or `MC3_PERF=5`).
- Extended playthrough (career progression, Atlanta/Detroit/Tokyo, rain, garage customization, additional races) to capture any remaining `ProgRec`s via `progcache_missing.bin` into `mc3dub.dkpk`.
- Remaining optional parity items: `hd_pack` background upload hook, `RECOMP_GL_UI_SCALE` pass invocation, `RECOMP_GL_DUMP` / F12 frame dumps, and removing `MC3_VULKAN` from Switch build options once Deko3D parity is signed off.
