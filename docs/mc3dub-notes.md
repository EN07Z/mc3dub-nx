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
- **Small per-draw data**: `dkCmdBufPushConstants` in <= 1 KiB chunks (well within 64 KiB limit and Ryujinx's staging limit).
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
| `fixed:fs_fallback` | FS | Generic fallback fragment shader (magenta diagnostic + logs missing key) |

### Game Shader Keying (`DKPK` v1)

- Key = FNV-1a 64 over stage tag + generated normalized GLSL source (for `ProgRec` records from `progcache.bin` and dumped GLSL from `RECOMP_GL_SHADER_DUMP`).
- Runtime `dk_shader.c` computes the exact same `(stage, vp_hash/psh_key)` lookup via `dk_pack_game_vs_key()` / `dk_pack_game_fs_key()`.
- Any missing shader key logs `[DK] MISSING SHADER ...` once, appends the `ProgRec` to `progcache_missing.bin` on SD for offline recompilation, and draws with `fixed:vs_fallback` / `fixed:fs_fallback`.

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

## Known Open Items / Console Checks

- `r5-deko3d-saltynx` verified visually in Ryujinx (`r14_race_full`, `r15_race_111`) from boot through full **San Diego ordered race**: logos, legal screen, title screen (`MIDNIGHT CLUB 3` right-side up!), profile select, main menu, garage (`BUY VEHICLES`, `PURCHASE`, `EXIT GARAGE`, `EXIT THE GARAGE? > YES/NO`), and **racing** (Scion tC, traffic, headlights, wet asphalt reflections, checkpoint pillar, Hank's Hotel neon, HUD gauges/timer/arrow, `sgn=1472`, `cz=46`, `zconv=104`, **`0` missing shaders** `97/111`, **`drop=0`**, **`cmd=4544K/12288K`**, **`pool=48127K/196608K`**).
- Earlier apparent "1-pixel white specks" were proved to be Windows `PrintWindow` writing `alpha = 0` on exact `#000000` pixels (flattened to opaque 24-bit RGB -> zero specks).
- Test `r5-deko3d-saltynx` on real Switch hardware (title takeover mode); check `[DK] nwindow initial transform=...` and `[saltynx]` lines in `mcdub3remix_log.txt`, Status Monitor Overlay FPS/RES rows, menu text, and race stability.
- Note: bottom-center rounded black rectangle under the car during the first ordered race (`r15_race_111/shot_255s.png`) needs verification against a GL reference capture (`GL=1`) or real Xbox footage (empty HUD bar vs `DEST_ALPHA` blend).
- Extended playthrough (career progression, Tokyo Challenge, rain, garage customization, multiple races) needed to capture any remaining `ProgRec`s into `mc3dub.dkpk`.
- Console hardware FPS & GPU time via `MC3_PERF` (emulator numbers are never used to compare speed).
- Remaining parity items: mipmap chain generation, 6-face cubemap upload, `hd_pack` background upload hook, `RECOMP_GL_UI_SCALE` pass invocation, `RECOMP_GL_THREAD` async queue, `RECOMP_GL_DUMP` / F12 frame dumps, and removing `MC3_VULKAN` from Switch build options once Deko3D parity is signed off.
