# mc3dub-nx Deko3D Port — Progress Log

## 2026-12-28

### Step 0: Workspace & Inputs
- Checked disk space: 171.1 GB free on `C:`.
- Verified `C:\devkitPro\libnx\include\deko3d.h`, `libdeko3d.a`, and `C:\devkitPro\tools\bin\uam.exe` (1.1.0).
- Created read-only snapshot at `C:\Users\Aykhan\Documents\recomps\base-mc3dub`.
- Re-initialized `C:\Users\Aykhan\Documents\recomps\mc3dub\mc3dub-nx` as a fresh local git repo (`65c3e12`, no upstream history), author `EN07Z <72707113+EN07Z@users.noreply.github.com>`.
- Created `C:\Users\Aykhan\Documents\recomps\ryu-data\mc3dub` from `ryu-data\itc` (`system/`, `bis/system/`, `Config.json` — no `sdcard/`).
- Extracted Remix EUR ISO (`7.8 GB`) outside repo to `C:\Users\Aykhan\Documents\recomps\mc3dub\game-remix-eur` (`4.6 GB`, 908 files).
- Started stage-1 lift (`make lift GAME=remix EDITION=eur`) in background.

### Step 1: Reading & Design
- Read `nv2a_backend.h`, `nv2a_present.h`, `gl_api.h`, `gl_vsh.{h,c}`, `gl_psh.{h,c}`, `nv2a_gl.h`, `hd_pack.h`, `gl_merge.h`, `deko3d.h`, `switch/mcdub3_env.example.txt`, `src/main.c`, `src/switch_nx.c`, `xboxrecomp/src/nv2a_vk/{CMakeLists.txt,switch_egl_stubs.c}`, and `renut-nx/docs/deko3d-native-renderer-kit.md`.
- Catalogued all fixed-pass shaders in `nv2a_gl.c`: `ui_prog`, `zconv`, `movie_prog`, `fxaa` (with CAS sharpen + 4:3 fill), `fill_steady`, `touchpad`, `color_to_depth`, `placeholder`.
- Confirmed `switch-sdl2`'s `sdl2.pc` pulls `-lEGL -lglapi -ldrm_nouveau`; will strip those from `SDL2::SDL2` when `MC3_DEKO3D=ON` and supply `switch_egl_stubs.c`.

### Step 2: Offline Shader Pipeline & `nv2a_dk` Backend
- Implemented `dk_pack.h`, `nv2a_dk.h`, `switch_egl_stubs.c`, `dk_shader.{h,c}`, `dk_state.{h,c}`, `dk_tex.{h,c}`, `dk_surf.{h,c}`, `nv2a_dk.c`, `CMakeLists.txt`.
- Implemented `tools/dk_emit.c` and `tools/dk_shaders.py`; fixed `gl_VertexIndex` -> `gl_VertexID` for `uam` 1.1.0 and `DkVsUniforms` 512-byte padding.
- Smoke-tested fixed + FFP + vertex-program + cubemap GLSL -> DKSH compilation with `uam.exe` (0 failures).

### Step 3: Lift, Build & Link Audit
- Extracted Remix EUR ISO to `C:\Users\Aykhan\Documents\recomps\mc3dub\game-remix-eur` (4.6 GB, 908 files, outside repo).
- `make lift GAME=remix EDITION=eur` succeeded in 4m47s (89 files, 157 MB, 1 edition variant `usa=1`).
- Wired `MC3_DEKO3D` (default ON on Switch) into `CMakeLists.txt`, `xboxrecomp/CMakeLists.txt`, `src/main.c`, and `switch/build.sh` (GL=1 kept temporarily for comparison).
- Added `switch/toolchain_win.cmake` and `switch/dkp_pkg_config.cmd` so MSYS2 CLANG64 CMake builds cleanly against `C:\devkitPro` without downloads or modifying `C:\devkitPro`.
- Built `mcdub3remix-nx-eur.nro` (46.3 MB) cleanly.
- Audited ELF and `build.ninja`: **zero** Mesa / EGL / GL / `drm_nouveau` / `nv2a_gl_install` / `nv2a_vk_install` symbols or libs linked; `dkDeviceCreate`, `dkQueueCreate`, `dkSwapchainCreate`, `dkShaderInitialize`, `nv2a_dk_install` linked from `libdeko3d.a`.

### Step 4: Ryujinx Validation (2 runs, 45s each)
- **Run 1** (11 fixed-pass DKSH modules): booted cleanly, initialized Deko3D (`1280x720`, `Z24S8`), played `rockstar.bik` / `sdlogo.bik` / `mc3intro.bik`, logged 3 missing game shaders and saved `progcache_missing.bin` (7,020 bytes = 3 NVPC records).
- Compiled captured `progcache_missing.bin` via `tools/dk_shaders.py` -> **15/15 DKSH modules** (31,488 bytes, 0 failures).
- Fixed delta frame-rate calculation in `nv2a_dk_prof_stats()` and hooked `g_mv.out_desc` movie-upscale binding in `dk_draw_raw()` with barrier.
- **Run 2** (15-module `mc3dub.dkpk`): **0 missing shaders** (`miss=0`, `sh=8/15`, `code=18K/16383K`), 0 `[DK-DBG]` errors, `rockstar.bik` (209 frames), `sdlogo.bik` (239 frames, 0 ms drop / 0 ms insert / 0 underruns), `mc3intro.bik`, steady 30.0 fps in Ryujinx (not a console speed comparison).

### Step 5: Study 3 Reference Deko3D Ports & Harden `nv2a_dk` (`r2-deko3d-hardened`)
- Release builds now go under `C:\Users\Aykhan\Documents\recomps\mc3dub\build\<release-folder>\` (`r1-deko3d\`, `r2-deko3d-hardened\`).
- Studied `SantiBros/SpiderMan2-2004-NX`, `ip-xc/thug2-nx`, and `nx-mod/haloce-nx` via GitHub API (no clones/downloads).
- Applied concrete improvements:
  - `DK_CMD_SLACK = 256` + `dk_cmd_add_mem` (`cbAddMem` 1 MiB overflow blocks) in `nv2a_dk.c` (`thug2-nx`).
  - `dk_fix_tile_size()` (`FixTileSize`) in `dk_tex.c` and `dk_surf.c` (`thug2-nx` / SwitchWakerHD).
  - Exact `pending_render` / `pending_transfer` / `descs_dirty` / `code_dirty` tracking with `DkTiledCacheOp_Flush` before `DkBarrier_Full` (`SpiderMan2-2004-NX`).
  - `dkSwapchainAcquireImage` + `dkQueueWaitFence` and `dkQueueIsInErrorState` checks (`thug2-nx`).
  - Log-and-flush before `dkMemBlockCreate` (`haloce-nx`).
  - Removed early `return;` in `fs_present_fxaa` (`tools/dk_shaders.py`).
  - Documented `uam` 1.1.0 patches 6–8 (`devkitPro/uam#7`) in `docs/mc3dub-notes.md`.
- Rebuilt `mc3dub.dkpk` (15 modules, 31.0 KiB, 0 failures) and staged `build\r2-deko3d-hardened\`.
- Verified ELF (zero Mesa/EGL/GL/`drm_nouveau` symbols) and 40s Ryujinx run:
  - **0 missing shaders**, **0 `[DK-DBG]` errors**, **0 `Pret` / `Invalid return` warnings**.
  - Reached `rockstar.bik` (209 frames), `sdlogo.bik` (239 frames, 0 ms drop / 0 ms insert / 0 underruns), `mc3intro.bik` at 30.0 fps (emulator pacing only, not a console speed comparison).

### Step 6: Fix Black Screen on Ryujinx & Hardware Crash Risks (`r3-deko3d-fix`)
- **Visual verification + RenderDoc captures (`r3_rdc1`, `r3_rdc2`)** exposed every root cause of the black screen in `r2-deko3d-hardened` and the real Switch crash risks:
  1. **Wrong `NV097` register offsets** (`dk_state.c`, `nv2a_dk.c`):
     - `build_psh_key()`: fixed `color_icw` `0xAC0`, `color_ocw` `0x1E40`, `alpha_icw` `0x260`, `alpha_ocw` `0xAA0`.
     - `fill_fs_ubo()`: fixed `u_c0` `0xA60`, `u_c1` `0xA80`, `u_fc0` `0x1E20`, `u_fc1` `0x1E24`, `u_fogcolor` byte order (R in low byte), and **`u_alpha_ref` `0x340`** (was `0x338`).
     - `dk_state.c`: fixed `blend_eq` `0x350` (was `0x340`), CW/CCW front-face winding flip for `OriginUpperLeft`, and default GL enums.
     - Re-captured `progcache_missing.bin` with the corrected combiner keys and rebuilt `mc3dub.dkpk` (15 modules, 32.5 KiB, 0 failures).
  2. **37.5 MiB/s GPU image-pool leak & OOM crash (`dk_tex.{h,c}`, `nv2a_dk.c`)**:
     - `dk_tex_bind_stage()` allocated a brand-new `DkImage` from the linear bump pool on every changed video frame (1.25 MiB × 30 fps = pool exhausted in ~5s, causing `white_desc` fallback and passing `UINT32_MAX` into `dkImageInitialize()` in `movie_gpu_update()` — a real Switch hardware crash).
     - Fixed by reusing `DkTexEntry`'s existing `DkImage` / descriptor in-place when `(va, w, h, fmt, is_cube)` matches (with `DkBarrier_Full` before overwrite), checking all 4 movie pool offsets against `UINT32_MAX`, and lowering `DK_UPLOAD_MEM_SZ` 48→32 MiB and `DK_IMG_POOL_SZ` 256→192 MiB.
  3. **`DkCopyBuf::rowLength` units bug (`dk_tex.c`)**:
     - Deko3D `DkCopyBuf::rowLength` is in **bytes** (`0` = tightly packed), not texels. Passing `w` (640 instead of 2560) made `rockstar.bik` and `sdlogo.bik` decode as all-black (`copy_000_e16` = 0 in RenderDoc `r3_rdc2`) while 1-bpp `R8` movie planes worked. Fixed across RGBA, R8, and DXT uploads.
  4. **Movie format `0x1E` (`X8R8G8B8`), timing, & CAS sharpen (`nv2a_dk.c`, `tools/dk_shaders.py`)**:
     - Added `fmt == 0x1E` support in the GPU movie upscale path with forced `alpha = 1.0f` (was `0.0f` because `X8R8G8B8` guest alpha is 0) and triggered `movie_gpu_update()` before binding in `dk_draw_raw()`.
     - Fixed AMD CAS sharpen formula in `dk_flip()`: `1.0f / (8.0f - 3.0f * sharpen)` instead of raw `0.5f` (which made `1.0 + 4.0 * wt = -1.0`, causing bright speckle rings). Added `span > 1e-6` guard in `fs_present_fxaa`.
  5. **Y-orientation alignment (`nv2a_dk.c`, `tools/dk_shaders.py`)**:
     - `CopyBufferToImage` (row 0 = top) and rendered `fs_movie_yuv` had opposite Y orientation under `OriginUpperLeft`. Kept `bit3=0` in `dk_flip()` and flipped `uv.y = 1.0 - vUV.y` inside `fixed:fs_movie_yuv` so both paths and NWindow agree.
  6. **Additional hardware safety guards (`nv2a_dk.c`, `dk_tex.c`)**:
     - Always pass `uboSize = sizeof(DkVsConsts)` (3072, 256-byte aligned) in `dkCmdBufPushConstants`.
     - Disabled texture stage guard, `b->direct[a].ptr` guard, 128-byte `DkCopyBuf` staging alignment, `dk_blit` and `dk_flip` rect clamping, non-positive movie stride guard, `appletGetAppletType()` pre-alloc log, and `draw_fullscreen_rect` preserving letterbox viewport/scissor.
- **Verified in Ryujinx (`r3_cap8`, 58s, `build\r3-deko3d-fix\`)**:
  - Zero Mesa/EGL/GL/`drm_nouveau` symbols linked (`aarch64-none-elf-nm`).
  - Zero compiler warnings, zero `[DK-DBG]` errors, zero image-pool OOMs, **0 missing shaders** (`sh=9/15`, `miss=0`, `code=21K/16383K`).
  - Visually inspected screenshots: **`rockstar.bik` (ROCKSTAR GAMES)**, **`sdlogo.bik` (ROCKSTAR SAN DIEGO)**, and **`mc3intro.bik` (DUB / KÖNIG / 3-panel garage)** all render **right-side up, sharp, in full color** at 30.0 fps in Ryujinx (not a console speed comparison).
  - Noted minor remaining cosmetic item: faint stray 1-pixel white dots on a few dark high-contrast edges of `mc3intro.bik` (`fs_movie_yuv` / `fs_present_fxaa` — check with `MC3_MOVIE_HD=0` and `RECOMP_GL_FXAA=0`).

### Step 7: Fix Post-Intro Solid Color, Black Screen & Missing 3D Geometry (`r4-deko3d-playable`)
- **Automated intro skip + multi-pass shader capture (`r4_skip1` → `r4_skip6`, `r4_race1`)**:
  - `r4_skip1` skipped into title/menus/tutorials and logged **35 new missing shaders** (`81,900` B -> solid magenta fallback). Compiled into `mc3dub.dkpk` (**50/50 DKSH modules**, 106.0 KiB, 0 failures).
  - `r4_skip2` eliminated all magenta but hit a post-intro black screen and offscreen surface resizing (`0x82FE2000`: `512x512 → 512x280 → 512x112`).
- **Fixed 6 core 3D rendering bugs (`dk_surf.{h,c}`, `dk_tex.{h,c}`, `nv2a_dk.c`)**:
  1. **Surface VA aliasing (`dk_surf.{h,c}`)**: look up color & depth surfaces by `va` alone (matching `nv2a_gl.c`), grow `DkImage` only when `pw > alloc_pw || ph > alloc_ph`, and keep `vw/vh/pw/ph` updated on reuse.
  2. **`g_dk.last_surf` guard (`nv2a_dk.c`)**: only update `last_surf` on screen-sized targets (`w >= 640 && h >= 400`) so `64x64` / `512x112` scratch targets are never presented by `dk_flip()`.
  3. **`rt_scale()` & RT barrier (`dk_tex.{h,c}`, `nv2a_dk.c`)**: compute `is_lin ? (1/w, 1/h) : (1, 1)` from the texture stage's actual format/rect before multiplying by `rt_scale()`, and emit `DkBarrier_Fragments | DkInvalidateFlags_Image` before sampling a rendered `DkSurf`.
  4. **`SET_SURFACE_CLIP` scissor (`nv2a_dk.c`)**: ported `surface_scissor()` from `nv2a_gl.c:3844`.
  5. **Paletted `0x0B` (`SZ_I8_A8R8G8B8`) decode + `pal_va` hashing (`dk_tex.c`)**: ported swizzled indexed-palette decoding from `nv2a_gl.c:1009` and bumped `DK_TEX_SLOTS` 1024→1536.
  6. **Upload-ring exhaustion (`drop=59535` → `drop=0`!) (`nv2a_dk.c`)**:
     - Added **`stride=0` hardware constant broadcast** for absent attributes (16 B instead of `vertex_count * 16`).
     - Added **interleaved-VBO attribute sharing** within each draw (avoided uploading the same interleaved buffer 5–8×).
     - Added a **512-entry per-slot `(vtx_epoch, ptr, stride, bytes)` cache** for instanced/multi-pass draws.
     - Raised `DK_UPLOAD_MEM_SZ` 32→96 MiB (32 MiB/slot) and added `up=%uK/%uK drop=%u` to `[perf] GL DK`.
     - Result: peak upload dropped from overflowing `>22 MiB` (`59,535` dropped draws/5s, floating buildings!) down to **`8.3–10.9 MiB / 32 MiB` with `drop=0` across all frames!**
- **Captured 3D city & garage shaders (`r4_skip3`)**:
  - `r4_skip3` logged **37 new 3D shaders** (`86,580` B). Compiled all captured `progcache_missing.bin`s into `mc3dub.dkpk` (**87/87 DKSH modules, 189.8 KiB, 0 failures**).
- **Verified in Ryujinx (`r4_skip6`, 110s & `r4_race1`, 135s)**:
  - **Zero** Mesa/EGL/GL/`drm_nouveau` symbols linked (`aarch64-none-elf-nm`).
  - **Zero** compiler warnings, **zero** `[DK-DBG]` errors, **zero** `[CRASH]`, **zero** image-pool OOMs, **zero** upload-ring drops (`drop=0`), **0 missing shaders** (`sh=80/87`, `miss=0`, `code=158K/16383K`).
  - Visually verified screenshots across the full boot→garage flow: `rockstar.bik`, `sdlogo.bik`, `mc3intro.bik`, title screen (`DOLBY DIGITAL` + `R*` spinner), full 3D San Diego flythrough (`FAT JOE`, `PARKING` neon, skyscrapers, motel, brick apartments, trees, road), tutorials (`69 Charger`, Oscar), and full 3D DUB Shop Garage (Scion tC, Oscar's R34, UI menu, `$6,000`, song titles).
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r4-deko3d-playable\` (`mcdub3remix-nx-eur.nro`, 87-module `shaders\mc3dub.dkpk`, env files, and `debug\mcdub3remix-nx-eur.elf`).
  - Confirmed `RECOMP_GL_SHARPEN=0` did not remove the ~10–20 faint 1-pixel white specks in dark shadows (`r4_race1/shot_90s.png`), isolating them away from CAS sharpen (likely `fs_present_fxaa` edge search or `uam` 1.1.0).

### Step 8: SaltyNX, Real-Switch Orientation, Gameplay Freezes & Full Race (`r5-deko3d-saltynx`)
- **SaltyNX overlay compatibility (`src/switch_saltynx.{h,c}`, GPL-3.0)**:
  - Clean C11 port of `StevensND/nfsmw-nx` `extras/saltynx-template/` (credits MasaGratoR & StevensND).
  - Connects to `SaltySD` once, maps the 4 KiB shared page, manages the 174-byte `SPF` block and 9-byte `NXRT` block.
  - Reports `SALTYNX_API = 1` (so Status Monitor Overlay's `API >= 1` enables the `RES` row).
  - Calls `saltynx_init()` from `switch_boot()`, `saltynx_heartbeat(1280, 720)` after every `dkQueuePresentImage()`, and `saltynx_update()` at 1 Hz in `dk_flip()`.
  - Guarded with `RECOMP_SALTYNX=0` opt-out (ON by default); retries back off to every 30 s after 5 attempts when SaltyNX is absent (cut Ryujinx `stdout` spam from `125 KB` to `17 KB`).
- **Orientation & menu-text fixes (`tools/dk_emit.c`, `tools/dk_shaders.py`, `dk_state.c`, `nv2a_dk.c`)**:
  - `r5_nofxaa` caught the `MIDNIGHT CLUB 3` skyscraper logo rendered upside down (offscreen RT-to-texture). Root cause: `nv2a_clip` stored render targets upside down under `OriginUpperLeft`, which also inverted `SET_SURFACE_CLIP` scissor relative to geometry.
  - Switched to **true `OriginUpperLeft`** (exact `thug2-nx` / Direct3D top-first row 0 convention): `nv2a_clip` emits `-(sw.y * u_surf.y - w)`, `vs_fullscreen` emits `p * (2, -2) + (-1, 1)`, removed `1 - vUV.y` hacks from `fs_movie_yuv` and `fs_touchpad`, and restored direct NV2A winding (`0x0900 -> DkFrontFace_CW`) in `dk_state.c` (`r7_arcade`).
  - Explicitly call `nwindowSetDimensions(nwin, 1280, 720)` and **`nwindowSetTransform(nwin, 0)`** before `dkSwapchainCreate()`, and log initial `transform` / `sticky_transform` (since `deko3d 0.5.0` never clears `HAL_TRANSFORM_FLIP_V` under `OriginUpperLeft`).
  - Removed `DkImageFlags_HwCompression` from `fb_imgs` so `deko3d 0.5.0`'s `Queue::decompressSurface()` (`SetWindowOriginMode::LowerLeft // ??`) never executes on present.
  - Added emergency `RECOMP_DK_FLIP_Y=1` runtime override in `mcdub3remix_env.txt`.
- **White-specks mystery solved**:
  - `r5_nofxaa` showed the stray specks persisted with `FXAA=0, SHARPEN=0`; inspecting raw PNG pixels revealed `(0, 0, 0, 0)` (`alpha = 0`) written by Windows `PrintWindow` on exact `#000000` pixels (composited onto white by image viewers). Flattening screenshots to opaque 24-bit RGB eliminated all specks.
- **Gameplay freeze / OOM / rendering fixes (`dk_tex.{h,c}`, `dk_surf.{h,c}`, `nv2a_dk.c`)**:
  - Bumped `DK_CMD_MEM_SZ` `12 MiB` -> **`36 MiB`** (12 MiB/slot); eliminated mid-frame `cbAddMem` `dkMemBlockCreate` overflows (race peaked at `4544K / 12288K`).
  - Added per-submission **vertex-program constant cache** (`vsc`, 96%+ hit rate in menus, ~65% in heavy racing) skipping redundant 3 KiB `push_ubo` commands.
  - Upgraded `DkImgPool` to a **coalescing free-list allocator with per-frame deferred frees** drained after `dkFenceWait`, eliminating texture/surface/movie/zconv resize leaks and in-flight clobbers.
  - Raised `DK_MAX_SURFS` `32` -> `64` with safe oldest-unused eviction and preserved full `vw`/`vh` across transient sub-clip clears (`128x128`).
  - Added `dk_surf_find_color_by_va()` / `dk_surf_find_depth_by_va()` — critical for shared color+depth VA `0x83157700` (`color_to_depth` headlights & `zconv` motion blur).
  - Protected `g_mv` reads under `g_mv_lock` in `dk_draw_raw()`, expanded texture full-hash threshold `4 KiB` -> `64 KiB`, clamped scissor to `zs->alloc_pw/ph`, and fixed `color_to_depth_pass` to pass `NULL, 0`.
  - Fixed **`dk_clear()`** to honor individual `R/G/B/A` color-mask bits (`flags & 0xF0`), which **completely eliminated** the top-left `128x128` black rectangle seen during racing (`flags = 0x80` alpha-only clear on `0x808FC000`!).
- **Full San Diego race verified in Ryujinx (`r13_sandiego`, `r14_race_full`, `r15_race_111`)**:
  - Captured **18** (`r13_sandiego`) + **4** (`r14_race_full`) new gameplay shaders and rebuilt `mc3dub.dkpk` (**87 -> 111 DKSH modules, 244.8 KiB, 0 `uam` failures**).
  - Visually verified boot, logos, legal screen, title screen, profile select, main menu, garage (`BUY VEHICLES`, `PURCHASE`, `EXIT GARAGE`, `EXIT THE GARAGE? > YES/NO`), and **full San Diego ordered race** (Scion tC, traffic, headlights, wet reflections, Hank's Hotel neon, checkpoint pillar, HUD timer/POS/gauges/arrow) with **`sh=97/111`, `miss=0`, `drop=0`, `sgn=1472`, `cz=46`, `zconv=104`, `cmd=4544K/12288K`, `pool=48127K/196608K`**, zero crashes, zero freezes, zero specks, zero top-left black box.
- **ELF audit & release staged (`build\r5-deko3d-saltynx\`)**:
  - Zero Mesa/EGL/GL/`drm_nouveau` libraries in `build.ninja` `LINK_LIBRARIES` (only `switch_egl_stubs.c` stubs satisfy unused SDL2 refs).
  - Verified `dkDeviceCreate`, `dkQueueCreate`, `dkSwapchainCreate`, `dkShaderInitialize`, `dkQueuePresentImage`, `nwindowSetTransform`, `nv2a_dk_install`, `saltynx_init`, `saltynx_heartbeat`, `saltynx_update` linked.
  - Staged `mcdub3remix-nx-eur.nro`, 111-module `shaders\mc3dub.dkpk`, `mcdub3remix_env.txt`, `mcdub3remix_env.example.txt`, `README_TEST.txt`, and `debug\mcdub3remix-nx-eur.elf`.

### Step 9: Graphical Fixes (Minimap, `L` Pink Layer, Cubemaps, Mips) & Major CPU Optimization (`r6-deko3d-opt`)
- **Real Switch hardware feedback on `r5-deko3d-saltynx`**: orientation, menu text, SaltyNX overlay, and entering gameplay all worked, but real hardware showed high CPU usage / poor performance, a broken race minimap, and a pink overlay when pressing `L` while driving.
- **Graphical fixes (`dk_surf.{h,c}`, `dk_tex.{h,c}`, `dk_state.{h,c}`, `nv2a_dk.c`, `tools/dk_shaders.py`)**:
  1. **Minimap & surface sizing (`dk_surf.{h,c}`, `nv2a_dk.c`)**: Rewrote `dk_surf_get_color()` to derive logical width from `pitch / bpp` and clip extents and **never shrink** `(w, h, pw, ph)` on sub-clips (fixes MC3's `175x451` minimap and `128x128` clears); honored `SET_CLEAR_RECT` (`0x1D98`/`0x1D9C`) scissor and 16/24-bit depth clear scaling in `dk_clear()`; keyed `dk_surf_get_depth()` by `(va, pw, ph)` and removed `DkImageFlags_HwCompression` from `Z24S8` for safe real-Tegra `zconv` sampling; cleared newly created surfaces; wired `RECOMP_GL_SMALL_SCALE`, square-pixel aspect, `rt_edge_fill`, `edge_trim`, `vw/s->w` present UVs, and white initialization of `steady_img[0..1]`.
  2. **Pink layer on `L` while driving**: Reproduced in `r16_minimap_L` (`race_HOLD_L_212s.png`), captured missing fragment shader `0xf9204b19a67c999d`, compiled into `mc3dub.dkpk` (**111 → 112 DKSH modules, 247.2 KiB, 0 failures**), and switched `fixed:fs_fallback` from solid magenta to a hardware-safe textured diffuse fallback (`t0 * vD0`, still logging unseen keys to `progcache_missing.bin` and forcing `white_handle` on stage 0 if the draw wanted a cubemap).
  3. **Cubemaps, mipmaps & samplers (`dk_tex.{h,c}`, `dk_state.{h,c}`, `nv2a_dk.c`)**: Added dedicated 1×1 black `DkImageType_Cubemap` dummy (never binds a 2D descriptor to `samplerCube`), full 6-face static cubemap upload, dynamic 6-face reflection cubemaps (`cube_from_surfaces()` via `dkCmdBufBlitImage`), native power-of-two 2D DXT & swizzled 32-bit mipmap uploads, fixed filter nibble `0 -> Linear` (only `== 1` is `Nearest`), bound real NV2A sampler state on RT/depth/cubemap stages, and passed `has_depth` into `dk_state_from_regs()`.
- **CPU & GPU-submission optimizations (`nv2a_pb_exec.c`, `nv2a_pb_scan.c`, `nv2a_backend.h`, `xbox_memory_layout.c`, `nv2a_dk.c`, `dk_tex.c`, `dk_surf.c`)**:
  1. **Unified table-driven pushbuffer executor (`nv2a_pb_exec_run`)**: Profiling (`r18` / `r18b`) revealed per-word cross-TU `nv2a_pb_exec_method()` dispatch took **21–44 ms/f** (62% of the render thread, 319 ns/word vs 4.6 ns/word in bulk). Replaced the hot loop with a register-pinned table-driven walker using a 2048-entry `s_mclass[]` LUT and `s_reg_only_run[]` contiguous run lengths (pure register-shadow packets become 1 store or 1 `memcpy`), inlined all hot packets, merged contiguous `DRAW_ARRAYS`, and batched `DMA_GET` updates to sync points + every 64 headers.
  2. **Backend flags (`NV2A_BACKEND_NO_CULL`, `NV2A_BACKEND_NO_TRIVIAL_IDX`)**: Disabled CPU bbox frustum culling by default on Deko3D (saved **3.2–4.3 ms/f** of CPU bbox scans that only skipped ~10% of draws) and eliminated trivial `0..N-1` index-buffer expansion & upload for `INLINE_ARRAY` / contiguous `DRAW_ARRAYS` (`dkCmdBufDraw` directly).
  3. **Streaming ring UBOs & O(1) Deko3D hot path**: Streamed all UBOs (`vsu`, `fsu`, `vsc`, `fix`) from the triple-buffered 256 B `upload` ring with top-of-frame `L2Cache | Shader` invalidation (zero inline WFI stalls; command buffer peak **4544 KiB → 192–256 KiB**, **23.6× smaller**); added 4096-bucket texture hash table, 1024-entry sampler LUT, dynamic-texture decay + 64-point 64-bit static hash, reusable decode buffer + Morton LUT, 64-bit RT/depth bloom filters, `zconv` caching, O(1) VP/FS/VSC/vcache caches, single packed 256 B `attr_const` buffer + `__builtin_ctz` vertex loop, 22-word raw state skip + full state shadow, and gated per-draw ARM-tick profiling on `MC3_PERF`.
  4. **Eliminated `recomp_spin_wake` thundering herd (`xbox_memory_layout.c`)**: Handled `nv2a_ack_flags()` inline and only signaled `nv2a_ack_thread` when `DMA_PUT != DMA_GET`, putting `nv2a_flag_thread` on a clean 1 ms sleep (cut `nv2a_flag_thread` from up to **38% → 2%**).
- **Measured verification in Ryujinx (`r18` → `r20_verify_opt`, full San Diego race + all buttons)**:
  - `nv2a_ack_thread` active CPU: **94–100% → 27–29%** of 1 core (race) / **39%** (heavy garage).
  - Pushbuffer `walk`: **21.0–44.2 ms/f → 3.1–4.5 ms/f** (~7–10× faster).
  - CPU bbox cull: **3.2–4.3 ms/f → 0.1 ms/f**.
  - Deko3D backend CPU: **5.7–9.3 ms/f → 3.8–4.4 ms/f** (820–970 draws/f); texture hashing **1.83 → 0.76 ms/f** (`hf=0`).
  - Total GPU/PB active CPU: **31.9–62.6 ms/f → 8.7–9.6 ms/f** (leaving **22.5–23.6 ms/f** idle headroom per 33.3 ms frame!).
  - Visually verified razor-sharp minimap, zero pink on `L`, clean dynamic car cubemaps, GPS map, Pause, HUD, and **`m=0` missing shaders (`100/112`)**.
- **Link audit & release staged (`build\r6-deko3d-opt\`)**:
  - Verified `-ldeko3d` only in `build.ninja` (zero Mesa/EGL/GL/`drm_nouveau`; only `switch_egl_stubs.c` stub in ELF).
  - Staged `mcdub3remix-nx-eur.nro`, 112-module `shaders\mc3dub.dkpk`, quiet production `mcdub3remix_env.txt`, `mcdub3remix_env.example.txt`, `README_TEST.txt`, and `debug\mcdub3remix-nx-eur.elf`.

### Step 10: Footage Diagnosis, Minimap Border Fix, 720p/1080p Defaults & GPU/CPU/Pipeline Optimization (`r7-deko3d-res-opt`)
- **Real Switch footage diagnosis (`media_1798488408437_ceb1510d.mp4`, handheld `r6-deko3d-opt`)**:
  - Explained why FPS dropped to 22–27 even when CPU (66–80%) and GPU (62–73%) weren't at 100%:
    1. Every compiled game fragment shader emitted an unconditional `discard` (`KIL`), disabling Maxwell Early-Z + Zcull on all 3D city overdraw (`GPU 86–91% @ 307.2 MHz` = `29–30 ms` at 30 FPS even at 480p!), compounded by missing Maxwell Tiled Cache, uncompressed `Z24S8`, and redundant cardinal taps in `fs_present_fxaa`.
    2. Complete CPU/GPU pipeline serialization: `nv2a_dk` submitted nothing until `dk_flip()`, which ran **after** `NV097_FLIP_STALL`'s vblank wait. Any frame over `33.33 ms` missed VSync #2 and stalled to VSync #3 (`50 ms` = 20 FPS), leaving both GPU (`27–29 ms / 43.5 ms` = `62–67%`) and CPU idle during the missed-vsync gap.
    3. Uncontended GIL takes (`~82k/s`) fired unconditional `WakeAllConditionVariable` broadcasts plus `2× QPC` and `xbox_gil_stat_take`/`kmw_add` mutexes even with `MC3_PERF` off.
- **RenderDoc root-cause fix for thin square minimap borders (`work-remix\emu_runs\rdc_minimap2\capture_02_frame7197.rdc`)**:
  - `event 9153` (`dk_clear`, `SET_CLEAR_RECT` logical `x=47..175, y=323..451`, `DkColorMask_A` alpha=0) used round-to-nearest `to_stored()`, clearing `x=[56..206]`, whereas `event 9208` (the `DstAlpha`/`InvDstAlpha` minimap background quad with `u_vpoff = (0.53125, 0.53125)`) rasterized `x=[56..207]`, leaving column `x=207` (and `y=451` on real Maxwell) blending against uncleared 3D scene alpha as a crisp 1-px dark border.
  - Switched `dk_clear()` (`SET_CLEAR_RECT`) and `dk_surface_scissor()` (`SURFACE_CLIP`) to `to_stored_ceil()`, plus a `±1 px` safety margin on alpha-only sub-rect clears (`(flags & 0xF0u) == 0x80u && !(flags & 0x3u)`).
- **Default 720p handheld / 1080p docked + live mode switching (`nv2a_dk.c`, `dk_surf.{h,c}`, `switch/mcdub3_env.example.txt`)**:
  - Default `RECOMP_GL_SCALE=auto`: **handheld `1280x720`** (`scale=1.5`, `1365x720` RT) and **docked `1920x1080`** (`scale=2.25`, `2048x1080` RT), with automatic live dock/undock & ReverseNX-RT reconfiguration (`dk_reconfigure_display()`, `dk_surf_cache_rescale()`, live SaltyNX `RES` heartbeat).
- **GPU, pipeline-overlap & CPU optimizations (`dk_pack.h`, `tools/dk_emit.c`, `tools/dk_shaders.py`, `nv2a_dk.c`, `dk_surf.{h,c}`, `nv2a_backend.h`, `nv2a_pb_exec.c`, `kernel_bridge.c`)**:
  - Dual-variant shader pack (`mc3dub.dkpk` rebuilt: **197 DKSH modules, 348.5 KiB, 0 `uam` failures**): fast **Early-Z** FS (`layout(early_fragment_tests) in;`, no `discard`) selected whenever alpha-test & signed-blend are inactive (**70–78% of all racing draws**), paired with full alpha-test/signed-blend variant when active.
  - Enabled Maxwell **Tiled Cache** (`DkTiledCacheOp_Enable`, `RECOMP_DK_TILED_CACHE=1`), hardware **`Z24S8` compression** (`DkImageFlags_HwCompression`, `RECOMP_DK_Z_COMPRESS=1`) + explicit `dkCmdBufResolveDepthValues()` before `zconv_pass`, full-screen swapchain **`dkCmdBufDiscardColor()`** (skips 8.3 MB/frame clear at 1080p), and deduplicated 4 redundant cardinal texture taps in `fixed:fs_present_fxaa`.
  - Added **mid-frame GPU command submission** every 256 draws (`cmdbuf_flush_midframe()`) and **pre-vblank `Nv2aBackend::flush()`** before `NV097_FLIP_STALL`'s vblank wait so the GPU renders concurrently instead of waiting until after vblank.
  - Eliminated uncontended `WakeAllConditionVariable` broadcasts in `gil_unlock()` and gated GIL `QPC`/stat/mutex calls behind cached `gil_perf_on()` (`MC3_PERF != NULL`) in `kernel_bridge.c`.
- **Dual-mode verification in Ryujinx & ELF link audit (`r21_1080p_opt`, `r22_720p_opt`)**:
  - **1080p docked (`r21_1080p_opt`)**: `docked 1920x1080, scale=2.25(auto)`, `2048x1080` RTs, `pool=107 MiB/192 MiB`, `cmd=320–384 KiB`, `m=0` (`112/197`), **70–76% Early-Z draws**, ~6–7 mid-frame GPU submits/f, **zero minimap border at 3× zoom**, crisp 1080p racing/L/ZL/R/B/Map/Pause.
  - **720p handheld (`r22_720p_opt`)**: `handheld 1280x720, scale=1.5(auto)`, `1365x720` RTs, `pool=65 MiB/192 MiB`, `cmd=256–320 KiB`, `m=0` (`112/197`), **72–78% Early-Z draws**, **zero minimap border at 3× zoom**, crisp 720p racing/L/Pause.
  - **ELF & link audit**: zero Mesa/EGL/GL/`drm_nouveau` libraries linked (`eglInitialize` resolves strictly to our 2-instruction `return 0` stub in `switch_egl_stubs.c:16`).
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r7-deko3d-res-opt\` (`mcdub3remix-nx-eur.nro`, 197-module `shaders\mc3dub.dkpk`, `mcdub3remix_env.txt`, `mcdub3remix_env.example.txt`, `README_TEST.txt`, `debug\mcdub3remix-nx-eur.elf`).

### Step 11: Real-Switch Video Diagnosis (Sub-30 FPS & RACE OVER Car Shake) & Full-Stack 30 FPS Optimization (`r8-deko3d-30fps`)
- **Real Switch footage diagnosis (`1.mp4` & `2.mp4` on handheld `r7-deko3d-res-opt`, confirming minimap border fixed)**:
  1. **Why `1.mp4` ran 14–22 FPS with CPU 58–87% & GPU 48–93% @ 307.2 MHz (worse with more cars)**:
     - **GPU side**: 720p (`2.25×` pixels vs 480p) at eco `307.2 MHz` + 7×/frame `cmdbuf_flush_midframe()` (`dkQueueFlush` -> `Queue::postSubmitFlush` thrashing Maxwell L2/Texture/Shader/Tiled Cache 7× mid-scene!) + overscaling `512x512` reflection RT (`0x82FE2000`) to `1024x768`/`1536x1080` + `1365x720`/`2048x1080` `zconv` + 6,912 B uber-`fs_present_fxaa` pushed GPU time to `34–46 ms/f` (> `33.33 ms`).
     - **CPU side**: With 3–6 cars in view (RenderDoc `passes 15–22`: ~100–140 extra draws + 14 shadow draws + heavy C++ virtual calls per car), Switch's 3 app cores @ 1020 MHz hit `216%` total load with `main` spending **41–43%** waiting on GIL (`10k` hand-overs/s), APU burning **33–36%** (`~300k powf/s`), 5 guest workers burning **36%**, ~700k+/s double-indirect `RECOMP_ICALL`s, and cross-core migrations — pushing CPU critical path to `40–61 ms/f` (`14–15 FPS, GPU 48–53%, CPU 86%`).
  2. **Why `2.mp4` (`RACE OVER`) had violently shaky cars**:
     - Frame-by-frame centroid tracking of the Dodge SRT-4 badge showed `±10–15 px` oscillation along the car's roll axis every rendered frame while the bridge and UI stayed rock-solid.
     - Root cause in `src/games/remix/recomp_manual.c`: original Xbox MC3 caps race physics `dt` at `1/30 s` (`0.0333 s`); `MC3_REALTIME=1` with `MC3_MAX_DT=0.0667f` fed `dt = 0.0625 s` at 16 FPS into MC3's car suspension spring-damper solver, causing numerical roll oscillation.
- **Fixes & full-stack optimizations implemented**:
  1. **Car suspension stability (`src/games/remix/recomp_manual.c`)**: Lowered default `MC3_MAX_DT` from `0.0667f` to **`0.042f`** in both `sub_00020880()` and `realtime_step()`.
  2. **Official Switch stock handheld 384 MHz GPU tier (`src/switch_nx.c`)**: Calls `apmSetPerformanceConfiguration(ApmPerformanceMode_Normal, 0x00020004u)` (`Cpu1020MhzGpu384MhzEmc1331Mhz`, opt-out `RECOMP_NX_GPU_384=0`) for +25% stock Nintendo handheld GPU headroom.
  3. **GPU fillrate, cache coherency & VBO/texture optimizations (`nv2a_dk.c`, `dk_surf.c`, `dk_tex.c`, `dk_pack.h`, `tools/dk_shaders.py`)**:
     - Removed 256-draw mid-frame `dkQueueFlush()` (`sub=703–805 -> 299–300`, exact 2 submits/frame: pre-vblank + flip).
     - Fixed `512x512` offscreen RT scaling (`w <= 512` / `w >= 640`) so `0x82FE2000` stays `512x512` and ran `zconv_pass()` at logical `768x480` (saves 19 MiB VRAM at 1080p and 2.25×–6.75× offscreen fillrate).
     - Split and slimmed present shaders (`fixed:fs_present_fxaa` switched to NVIDIA FXAA 3.11 Console 5-step without dead `bars()` loop: `6912 B -> 4864 B`; added `fixed:fs_present_fast` `2048 B` and `fixed:fs_present_bars` `2560 B`; trimmed `fixed:fs_fill_steady` 72→16 taps `6912 B -> 2048 B` and moved before `fbv` bind). Rebuilt **`mc3dub.dkpk` = 199 DKSH modules (346.2 KiB, 0 failures)**.
     - Added **24 MiB GPU Static VBO Cache** (`svbo_mem` carved from `upload_mem`, zero net RAM increase) with 8-point 64-bit hash + `stable_frames >= 4` once-per-frame verification and cut static `bytes_hash` from 64→16 samples.
  4. **GIL, 3-core pinning without priority inversion, APU & inline `RECOMP_ICALL` (`kernel_bridge.c`, `win32_compat.c`, `main.c`, `xbox_memory_layout.c`, `apu_vp.c`, `recomp_types.h`, `recomp_dispatch.c`, `CMakeLists.txt`)**:
     - Replaced broadcast `s_gil_cv` with a **16-slot directed ticket condvar ring** (`s_gil_cv[16]` + `s_gil_yield_cv`), defaulted **`RECOMP_GIL_EAGER=1`** on Switch, and expanded `kernel_call_tries_first()` to non-blocking sync/query ordinals + zero-timeout `NtWaitForSingleObject`/`KeWaitForSingleObject` fast path.
     - Dedicated 3-core pinning (`RECOMP_NX_PIN=1`): `game:0` Core 0 (`0x3A`), `nv2a_ack_thread` Core 1 (`0x3A`), `mcpx_apu_frame_thread` Core 2 (`0x2C`), `kernel_timer_thread` Core 2/0 (`0x2B`, raised above APU after catching Core 2 priority inversion in `r23`), guest workers Core 2/0 (`0x5`).
     - APU: 4096-entry static float `attenuate()` LUT (~300k `powf/s` removed), skip `0xFFF` silent bins, cached pitch `exp2f` & SVF LPF coefficients, mono LPF copy, gated peak scans on `RECOMP_APU_TRACE`, and **`-O3`** on `xbox_apu`, `xbox_kernel`, and `xbox_nv2a_dk`.
     - Exported `g_recomp_flat_table`/`base`/`span` and inlined `recomp_lookup_fast()` directly in `RECOMP_ICALL*`/`RECOMP_ITAIL`.
- **Dual-mode verification in Ryujinx (`r24_720p_verify`, `r25_1080p_verify`) & ELF link audit**:
  - **720p handheld (`r22` → `r24`)**: `main` GIL wait **42–43% → 13–14%**, GIL hand-overs **10,070–10,397/s → 4,231–4,512/s**, guest workers **36% → 7%**, APU **33–34% (`worst 3–5 ms`) → 21–29% (`worst 0–1 ms`)**, Deko3D backend CPU **5.79–6.75 → 4.51–5.55 ms/f** (`tx`: `1.57–1.81 → 0.94–1.12`, `dr`: `0.74–0.98 → 0.44–0.57`, `svbo=8468K h=13.9k–21.4k`), PB `fw` headroom **0.45–10.61 → 21.75–24.23 ms/f**, `sub` **703–788 → 299–300**, `pool` **65.1 → 59.0 MiB**, `m=0` (`112/199`).
  - **1080p docked (`r21` → `r25`)**: `main` GIL wait **41–42% → 11–12%**, GIL hand-overs **10,023–10,238/s → 3,754–4,060/s**, guest workers **36–37% → 7%**, Deko3D backend CPU **6.40–7.80 → 5.10–5.46 ms/f** (`tx`: `1.78–2.01 → 1.05–1.10`, `dr`: `0.87–1.13 → 0.52–0.58`, `svbo=8473K h=16.1k–20.2k`), PB `fw` headroom **0.09–9.49 → 22.05–22.90 ms/f**, `sub` **740–798 → 300**, `pool` **107.5 → 88.1 MiB** (-19 MiB!), `512x512` RT confirmed native `512x512`, `0x00020004 (384 MHz): ok (0x0)`, `m=0` (`112/199`), zero `progcache_missing.bin`, visually spotless 720p & 1080p racing/L/B/Map/Pause with zero minimap borders.
  - **ELF & link audit**: zero Mesa/EGL/GL/`drm_nouveau` libraries linked; `apmSetPerformanceConfiguration`, `g_recomp_flat_table`, `xbox_nx_pin_core` confirmed linked.
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r8-deko3d-30fps\`.

### Step 12: Real-Switch Core 0 Bottleneck Diagnosis & Lifted AArch64 Codegen Overhaul (`r9-deko3d-core0-30fps`)
- **Real Switch footage diagnosis (`media_1798496041599_afa6324a.mp4` / `2026122902124100_c.mp4`, 23.5s handheld `r8-deko3d-30fps`)**:
  - Confirmed `r8` resolved all GPU, Core 1, Core 2, RAM, and finish-line car-shake issues on real Switch: GPU ran at **384.0 MHz** at only **46–80%** (`4s`: `29 FPS, GPU 77%@384`; `14–17s`: `20–21 FPS, GPU 46–49%@384`), Core 1 (`nv2a_ack_thread`/Deko3D) at **20–39%**, Core 2 (`APU`+bg) at **21–36%**, RAM bandwidth **14–19%**, zero car shaking.
  - Pinpointed the **single remaining bottleneck**: **Core 0 (`game:0`, lifted Xbox main thread on 1 Cortex-A57 core @ 1020 MHz) pegged at 92–98% every second** (`34–50 ms/frame` in downtown San Diego).
- **AArch64 ELF disassembly audit (`mcdub3remix.elf`, 21,374 lifted functions, `41.70 MB` `.text` thrashing Cortex-A57's 48 KiB L1I / 2 MiB L2)**:
  1. `static RECOMP_TLS char path[65536]` in `kernel_bridge.c:3784` (+ `5.9 KiB` `s_jmp[32]` in `xbox_memory_layout.c`) pushed every guest register to TLS offset `0x10950–0x10aa0` (>64 KiB), forcing 2 `add` insns + burning 5 callee-saved regs (`x19..x23`) + repeated `bl __aarch64_read_tp` under `-mtp=soft`.
  2. `MEM8/16/32/MEMF/MEMD` (771,188 sites) were `volatile`, forcing GOT reload of `g_xbox_mem_offset` after every store and blocking CSE, LICM, register caching, and `stp`/`ldp`.
  3. `-fPIE` without `-fvisibility=hidden` forced double-indirect GOT loads; missing `-fno-math-errno -fno-trapping-math` blocked 1-insn `fsqrt`/`frint*`; `recomp_frndint`/`recomp_fist` called libm `floor`/`fmod`/`ldexp` on every `_ftol2` (844 sites).
  4. 59,356 `XMM_` SSE ops across 4,051 functions bounced scalar loops through TLS memory; 14,376 `RECOMP_ICALL*` sites performed 3 volatile global RMWs + GOT checks; 3,725 pure straight-line leaf functions emitted `RECOMP_PREEMPT()` stack frames; `xbox_cs_shadow()` took a global `SRWLOCK` on every `RtlEnter/LeaveCriticalSection`; `fence_spin_hook` busy-spun ~90k–112k GIL takes/s while waiting for GPU/vblank.
- **Fixes & Core 0 optimizations implemented**:
  1. **Packed `RecompCpu` + 3-insn inline TLS (`xbox_memory_layout.{h,c}`, `recomp_types.h`, `kernel_bridge.c`, `kernel_rtl.c`, `recomp_trace.c`, `ohci.c`, `main.c`, `difftest.c`)**: consolidated 35 scattered `RECOMP_TLS` globals into one 16B-aligned `RECOMP_TLS RecompCpu g_recomp_cpu` (keeping `.tdata`/`.tbss` align **16** — fixed a libnx/Ryujinx `KThread.GetThreadName` crash caused by `aligned(64)` in `r26`) and lazily heap-allocated `path[65536]` & `s_jmp[32]` per thread (TLS `>68 KiB → 2.7 KiB`). On Switch AArch64, `recomp_cpu_ptr()` uses 3-insn `const` inline asm (`mrs tpidrro_el0; ldr [x,#504]; add #:tprel_lo12:g_recomp_cpu`), removing ALL `bl __aarch64_read_tp` calls and enabling paired `ldp`/`stp`.
  2. **Non-volatile lifted RAM + pure `const` `recomp_mem_base()` (`CMakeLists.txt`, `recomp_types.h`)**: added `-DRECOMP_MEM_VOLATILE= -fvisibility=hidden -fno-math-errno -fno-trapping-math -fomit-frame-pointer` to Switch `MC3_GEN_FLAGS`; `recomp_mem_base()` uses `const` `adrp + ldr :lo12:g_xbox_mem_offset` (1 load/function even under `-fno-strict-aliasing`), preserving `volatile` on `MMIO_RD/WR*` and `"memory"` clobber on `recomp_spin_hint()`'s `yield`.
  3. **AArch64 NEON `XMM_*` + hardware `frintn/m/p/z` + `tools/opt_gen_nx.py`**: UB-free unaligned 128-bit NEON vector ops (`recomp_u_f32x4`, `vaddq`/`vsubq`/`vmulq`/`vdivq`/`vbslq`/bitops/compares/zip/constant shuffle, exact x86 NaN/tie-break semantics — no `-ffp-contract=fast`); 1-insn `frintn/m/p/z` + `fcvtzs` in `recomp_frndint`/`recomp_fist` (zero libm calls in `_ftol2`). Repeatable `tools/opt_gen_nx.py` localized **12,692 `xmm*` + 170 `mm*` + 20 `esp`** across **4,129 functions** (28,202 wrapped calls, 0 skips) and stripped `RECOMP_PREEMPT()` from **3,725 pure straight-line leaf functions** (frameless ARM64 leaves).
  4. **Lean `RECOMP_ICALL` + lock-free `xbox_cs_shadow()` + non-spinning fence wait (`recomp_types.h`, `recomp_dispatch.c`, `kernel_rtl.c`, `recomp_manual.c`, `switch/mcdub3_env.example.txt`)**: `noinline cold` `recomp_icall_resolve_slow()` + `#ifdef RECOMP_ICALL_TRACE` gating (OFF on Switch); lock-free `__atomic_load/store_n` (`ACQUIRE`/`RELEASE`) in `xbox_cs_shadow()`; `200 µs` `svcSleepThread(200000)` with GIL suspended in `fence_spin_hook()` when ahead of GPU/vblank (`MC3_FENCE_SLEEP=1`, opt-out `0`); `MC3_PERF`-gated `[perf] Core0 main frame: work=... ms/f wait=... ms/f` timer.
- **ELF audit & dual-mode Ryujinx verification (`r28_720p_final`, `r29_1080p_final`)**:
  - **Code & I-cache footprint**: `.text` **41,696,688 B → 30,338,096 B (−11.36 MB / −27.2%)**, NRO **47,380,677 B → 35,801,285 B (−11.58 MB / −24.4%)**, TLS **68,272 B → 2,712 B** (`.tdata` `0x150`, `.tbss` `0x948`, both align 16), **0** `bl __aarch64_read_tp` calls in lifted code, **0** Mesa/EGL/GL/`drm_nouveau` libraries linked.
  - **720p handheld (`r24` → `r28_720p_final`)**: `[NX] RecompCpu inline TLS check: OK`, `game:0` CPU **69–71% → 35–40%**, `main` GIL takes **68.8k–101.7k/s → 5.4k–5.7k/s**, `main` GIL wait **13–14% → 10–11%**, `00422D80` wait **12–17% → 2–3%**, `main` in kernel calls **10–15 ms/s → 7–11 ms/s**, `Core0 main frame: work=13.49–16.22 ms/f wait=17.14–19.22 ms/f`, `APU worst lateness 0 ms`, `GL DK 30.0/s 1280x720`, `pool=58625K`, `sub=299–300`, `m=0` (`111/199`), zero `progcache_missing.bin`.
  - **1080p docked (`r25` → `r29_1080p_final`)**: `[NX] RecompCpu inline TLS check: OK`, `game:0` CPU **64–73% → 35–37%**, `main` GIL takes **48.3k–112.2k/s → 5.6k–5.7k/s**, `main` GIL wait **11–12% → 9%**, `00422D80` wait **7–17% → 1–2%**, `main` in kernel calls **11–15 ms/s → 3 ms/s** (`ord 277`/`294` lock-free), `Core0 main frame: work=14.12–15.28 ms/f wait=18.21–19.37 ms/f`, `APU worst lateness 0 ms`, `GL DK 30.0/s 1920x1080`, `pool=87648K`, `sub=299–300`, `512x512` RT preserved, `0x00020004 (384 MHz): ok (0x0)`, `m=0` (`107/199`), zero `progcache_missing.bin`.
  - Visually verified crisp 720p & 1080p racing/L/Pause screenshots (pixel-identical, zero minimap border, zero pink L layer).
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r9-deko3d-core0-30fps\`.

### Step 13: Real-Switch `r9` Video Analysis, Profile-Guided Core 0 Native C/NEON Overrides, Fixed `x27`/`x28` ABI, `.text.hot` Packing & `kernel_bridge` Fixes (`r10-deko3d-30fps-locked`)
- **Real Switch handheld footage diagnosis (`media_1798540364149_a82a1a4d.mp4` / `2026122913515000-462F591C8D776543302AD2034FCC98B6.mp4`, 30.0s, 720p on `r9-deko3d-core0-30fps`)**:
  - Confirmed `r9` raised downtown San Diego racing from 20–21 FPS to **27–30 FPS** across most of the race (`f_05..f_12`: `30, 30, 30, 30, 30, 30, 29, 30 FPS`), with GPU at `46–77%` (`460.8 MHz`), Core 1 at `26–62%`, Core 2 at `21–44%`, RAM at `16–18%`.
  - Worst dips (**22–25 FPS**, e.g. `f_25`: `FPS 22 | CPU [98% 62% 44% 37%] 98%@1026.9 | GPU 53%@460.8`) remained **100% Core 0 (`game:0`) pegged at 96–98%** during dense 6-racer + 4-cop + smoke pileups.
- **Exact Core 0 function-level profiler (`src/mc3_func_prof.c`, `MC3_FUNC_PROF=OFF` by default, run `r32_prof`)**:
  - Built a zero-race `-finstrument-functions` + 2 kHz Core-2 sampler measuring ONLY active Core 0 frame work (between `sub_004165A0` exit and next entry); captured **75,139 active Core 0 samples across 1,452 live San Diego racing frames** (`179.7M` calls, `2,924` distinct functions) → saved ranked list to `config/remix/hot_funcs_nx.txt`.
  - Found extreme Cortex-A57 I-cache locality: Top 50 functions = `42.7%` self time (`109.5 KiB`), Top 200 = `72.7%` (`495.5 KiB`), Top 300 = `79.6%` (`780.5 KiB`), Top 600 = `89.3%` (`1.42 MiB`) — previously scattered across `30.34 MiB` of `.text`.
  - Caught 4 major remaining Core 0 hotspots: (1) `sub_004163C0` (`D3DDevice::KickOff`, `47.8/f`) spinning on `0xFD100410` bit `0x10000` via `RECOMP_SPIN_HINT()`, triggering `recomp_spin_yield()` ~12×/frame; (2) GCC rematerializing `mrs tpidrro_el0` + `ldr [x,#504]` + `add` **`15,885` times** (`47,655` insns) and `adrp + ldr` **`26,785` times** (`53,570` insns) across hot code after every `bl` call; (3) `kernel_call_tries_first()` calling `getenv("RECOMP_KERNEL_FAST")` and `kernel_thunk_dispatch_body()` calling `GetTickCount()` on every kernel call (~100k–143k/s); (4) ~39% of Core 0 self time concentrated in 53 compact D3D8/math/frustum/material/mesh/WMA functions.
- **Core 0 optimizations implemented**:
  1. **Fixed-register AArch64 guest ABI (`-ffixed-x27 -ffixed-x28`, `RECOMP_FIXED_REGS=1`, `xbox_memory_layout.{h,c}`, `recomp_types.h`, `main.c`, `kernel_bridge.c`, `ohci.c`, `CMakeLists.txt`)**: 10-instruction AAPCS64-compliant `xbox_call_guest_asm` trampoline pins `x27 = g_xbox_mem_offset` and `x28 = &g_recomp_cpu` across all 21,374 lifted functions and `recomp_fast_nx.c` (with `-ffixed-x27 -ffixed-x28` pass-through preservation on `recomp_manual.c`, `difftest.c`, `bink_native.c`). Eliminated **all `15,885` `mrs tpidrro_el0` reloads (`→ 0` in lifted/native code)** and **70% of `adrp` reloads (`26,785 → 8,052`)**, replacing them with `146,795` direct `x27` RAM refs and `201,910` direct `x28` `RecompCpu` refs in hot code.
  2. **53 Profile-Guided Native C / AArch64 NEON Overrides (`src/games/remix/recomp_fast_nx.c`, `-O3 -ffp-contract=off`, `.text.hot`, `~39%` of Core 0 self time)**:
     - Wave 1 (37 funcs): `sub_004163C0` (`D3DDevice::KickOff` spin/GIL-yield elimination + `xbox_nv2a_kick_put()`), `_ftol2` (`sub_002DAE60`), `sub_0041A2C0`, `sub_000E8F30`, NEON matrix/vector/frustum/Euler/invsqrt suite (`sub_0008AB20`, `sub_0008B5D0`, `sub_0008B5F0`, `sub_001A2C70`, `sub_00086DE0`, `sub_0008AF80`, `sub_0008B080`, `sub_002D3040`, `sub_00418C70`, `sub_00418D00`), D3D8 submission & state-block suite (`sub_00416860`, `sub_00412D80`, `sub_00412DB0`, `sub_004137F0`, `sub_004123D0`, `sub_00415130`, `sub_00414EB0`, `sub_00414F10`, `sub_00415010`, `sub_00413240`, `sub_00416020`, `sub_004201E0`, `sub_0041DCF0`, `sub_0041DD70`, `sub_00417820` with `memcpy` index batching, `sub_000E74A0`, `sub_000DCF10`, `sub_00416DFF`), D3DX/Resource (`sub_004145D0`, `sub_00414610`, `sub_0037C901`, `sub_0037D396`), and WMA `GetBits` (`sub_0042B3CC`).
     - Wave 2 (16 funcs, fixed `Mat4Mul` operand order caught via screenshot check in `r34`): `sub_00418AA0` (NEON `Mat4Mul`, 1.24M calls), `sub_00420280` (`D3D::LazySetCombiners`, inlines 29 calls to `4201E0`), `sub_0041CC20` (`LazySetTextureState`), `sub_00413950` (`UpdateViewportAndFog`), `sub_00415530` (`SetVertexShader`), `sub_0041DAF0` (`LazySetTransforms`), `sub_001A2F40` (2nd fused NEON `Frustum_TestSphere`), `sub_0019A460` + `sub_0019FCE0` (light lookup), `sub_0037F975` (`D3DXEffect::ApplyPass`), `sub_000E4F30` (`Texture::Bind`), `sub_0004F4F0` + `sub_0004FB50` (`Material::Apply`/`DrawPasses`), `sub_000DD480` + `sub_000DD550` + `sub_000E9360` (mesh subset/group draw loops).
  3. **Call-Site Inlining, Expanded Preempt Stripping & Cortex-A57 `.text.hot`/`.text.unlikely` Packing (`tools/opt_gen_nx.py`, `work-remix/gen/recomp_types.h`)**:
     - Renamed 53 overridden functions to `sub_XXXXXXXX_orig`; inlined `841` direct `_ftol2` + `30` `sub_0041A2C0` call sites; stripped `RECOMP_PREEMPT()` from `7,442` more non-looping/non-ICALL/non-recursive functions (`11,167` total).
     - Annotated **484** hottest Core 0 racing & `timer`-DPC (`0x00446xxx`, `sub_000172DE`) functions with `RECOMP_HOT_FUNC` (`hot`, `-O3`, `.text.hot`) and **18,731** untouched cold functions with `RECOMP_COLD_FUNC` (`cold`, `-Os`, `.text.unlikely`) using `libnx` `switch.ld`'s native `.text.hot`/`.text.unlikely` sections.
  4. **`kernel_bridge.c` Hot-Path Fixes**: Moved `getenv("RECOMP_KERNEL_FAST")` inside `if (on < 0)` in `kernel_call_tries_first()` and gated `GetTickCount()` behind `!xbox_log_quiet()` in `kernel_thunk_dispatch_body()` — cutting racing `main thread in kernel calls` from `10–16 ms/s` down to `1–2 ms/s`.
- **ELF audit & dual-mode Ryujinx verification (`r35_720p_r10v2_fix`, `r36_1080p_r10`)**:
  - **Code & I-cache footprint**: `.text` **30,338,096 B → 28,056,560 B (−2.28 MB vs `r9`, −13.64 MB / −32.7% vs `r8`)**, NRO **35,801,285 B → 33,319,109 B (−2.48 MB vs `r9`, −14.06 MB / −29.7% vs `r8`)**, TLS **2,712 B** (`.tdata` `0x150`, `.tbss` `0x948`, both align 16), **0** `mrs tpidrro_el0` in all lifted & native code, **0** Mesa/EGL/GL/`drm_nouveau` libraries linked.
  - **720p handheld (`r28_720p_final` → `r35_720p_r10v2_fix`)**: `[NX] RecompCpu inline TLS check: OK`, `Core0 main frame: work` **14.65 → 12.82 ms/f** (min `9.64 ms/f`, **−12.5%**), `game:0` CPU **37.45% → 32.64%** (`29–35%`, per 1k draws **32.60% → 27.42% = −15.9%**), `main` GIL wait **9.7% → 8.0%** (`7–9%` racing), racing `main` kernel calls **10–16 → 1–2 ms/s**, `GL DK 30.0/s 1280x720`, `pool=58661K`, `sub=300`, `APU worst lateness 0 ms`, `m=0` (`112/199`), zero `progcache_missing.bin`.
  - **1080p docked (`r29_1080p_final` → `r36_1080p_r10`)**: `[NX] RecompCpu inline TLS check: OK`, `Core0 main frame: work` **14.83 → 12.92 ms/f** (min `9.61 ms/f`, **−12.9%**), `game:0` CPU **36.73% → 32.36%** (`30–35%`, per 1k draws **33.55% → 28.19% = −16.0%**), `main` GIL wait **9.4% → 8.5%**, steady racing `main` kernel calls **3–13 → 1–5 ms/s**, `GL DK 30.0/s 1920x1080`, `pool=88166K`, `512x512` RT preserved native `512x512`, `0x00020004 (384 MHz): ok (0x0)`, `sub=300`, `m=0` (`112/199`), zero `progcache_missing.bin`.
  - Visually verified 100% pixel-identical 720p & 1080p driving/L/Map/Pause screenshots (zero minimap border, zero pink L layer, crisp reflections/lighting).
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r10-deko3d-30fps-locked\`.

### 2026-12-29 — `r11-deko3d-visual-fixes` (Half-Black Signs, Blank Intro Movies & Garage UI Zoom)
- **Real Switch hardware confirmation on `r10-deko3d-30fps-locked`**:
  - User screenshot confirmed **locked `FPS 30` with `CPU [52% 34% 17% 49%] 52%@1018.3 | GPU 73%@384.0 | RAM 16%@1329.1`** during a 6-car San Diego race (`POS 6/6`).
  - User reported 3 visual bugs (with video & two screenshots): (1) UI zooms in/out when switching cars in Buy Vehicles; (2) building signs (`PARKING`, Hank's `HOTEL`) render half-black; (3) Rockstar Games intro is blank at boot.
- **Root causes diagnosed (RenderDoc `capture_01_frame5926.rdc` + live boot/video analysis)**:
  1. **Half-black building signs (`dk_tex.c:1231`, `nv2a_dk.c:1259`)**:
     - Captured Hank's Hotel in RenderDoc (`r37_rdc_r10\capture_01_frame5926.rdc`, event `2953`, `TEX 70947 64x32 BC1_UNORM mips=4`). Mip 0 (`64x32`) had `x=0..31` intact (`LET`) and `x=32..63` (`OH`) `0/1024` solid black, while mip 1 (`32x16`) had the complete `LETOH` (`HOTEL`) intact.
     - Frame-wide BC audit proved **4/4 `(64x32, mips=4, BC1)`** and **`(32x32, mips=4, BC3)`** were half-black while `mips=1` textures of the exact same dimensions were 100% intact.
     - Exact cause: `dk_tex.c` guarded `dk_fix_tile_size()` with `if (n_mips == 1u && !is_cube)`. Because `h = 32` DXT (`rows = 32/4 = 8`) is the **only** power-of-two height where `deko3d` 0.5.0 shrinks level 0's tile height from `TwoGobs` (16 rows) to `OneGob` (8 rows) while leaving the TIC descriptor/engine at `TwoGobs`, skipping `dk_fix_tile_size()` when `n_mips > 1` corrupted all mipmapped `h = 32` DXT building signs identically on real Switch hardware and Ryujinx.
     - **Fix**: Call `dk_fix_tile_size(&lm, dxt_ok ? ((h + 3u) / 4u) : h)` unconditionally in `dk_tex.c` (matching `plume_deko3d.cpp`) and `dk_fix_tile_size(&lm, size)` for dynamic cubemaps in `nv2a_dk.c`.
  2. **Blank Rockstar Games & Rockstar San Diego intro movies (`dk_tex.c`)**:
     - `rockstar.bik` (209 frames) and `sdlogo.bik` (239 frames) keep `bink_native.c`'s CPU `BinkCopyToBuffer` path into a `640x480` linear (`is_lin=1`) guest texture (`1,228,800 B`).
     - `dk_tex.c:1091` only called `bytes_hash_full()` for `must_recheck` (omitting `is_lin`, unlike `nv2a_gl.c:1309`). Its 16-point `bytes_hash()` used `step = 1,228,800 / 16 = 76,800 = 30 * 2560`, landing **solely on column `x = 0..1`** (pure black border) on every frame — live boot telemetry showed `tx(st=0 fa=0 hs=147 hf=0 up=0)` across `rockstar.bik` and `hs=142 hf=0 up=1` across `sdlogo.bik` (frozen on black Frame 0).
     - **Fix**: Always call `bytes_hash_full()` for linear (`is_lin`) textures (zero overhead during 3D racing: `hf=0` confirmed), use an odd 8-byte stride (`step |= 8u`) in `bytes_hash()` so sampled hashes sweep across X and Y, and add a single-pass fast upload path for linear `0x1E` (`X8R8G8B8`, ORing `0xFF000000u` straight into the upload ring).
  3. **Garage UI zooming in/out when switching cars (`tools/dk_shaders.py`, `fixed:fs_fill_steady`)**:
     - Frame-by-frame analysis of the Switch garage video (`z_025..z_041`) showed that `r8`'s trimmed 16-tap single-column `fs_fill_steady` (`lit <= 5`) falsely tripped `bars() == true` (`lit16 = 0/16`) when the dark garage tire stack scrolled past the right edge while the left UI margin was dark outside the rounded frame box — zooming the 16:9 UI into `u_crop` and back out after the next car arrived.
     - **Fix**: Restored the full `3 × 12` (72-tap) grid across both outer bands on the `1×1` steady target (`< 0.001 ms`), tightened detection to require **both** bands genuinely black (`litL <= 1 && litR <= 1`, since loading-screen circles are already frozen via `fill_freeze`), and added a `3×3` interior probe to hold `steady` unchanged across full-screen fade-to-black transitions. Rebuilt **`mc3dub.dkpk` = 199 DKSH modules (351.8 KiB, 0 failures)**.
- **Verification (`r38_720p_r11_verify` + RenderDoc `capture_01_frame6159.rdc`, `r39..r43` 1080p, full 297-frame Switch video simulation)**:
  - **Building signs**: `r38\hotel_fixed_225s.png` shows the complete glowing vertical **`H O T E L`** sign on Hank's Hotel (and vertical `MOTEL` sign in menus); RenderDoc BC audit dropped half-black `(64x32, mips=4, BC1)` from **4/4 → 0/4** and `(32x32, mips=4, BC3)` to **0**.
  - **Boot intro movies**: `r38\boot_21s.png` (yellow **Rockstar Games** logo), `r38\boot_29s.png` (purple **Rockstar San Diego** logo), and `r38\boot_40s.png` (**MC3 Intro**) all render crisply from boot (`hf` active during boot movies, `hf=0` during 3D racing).
  - **Garage UI zoom**: Exact shader simulation across all 297 frames (10 fps) of the user's Switch garage recording dropped false-zoomed frames from **19 (`r10`) → 0 (`r11`)** with an 8× safety margin (`min(max(litL, litR)) = 8/36` vs threshold `<= 1/36`).
  - **Performance & hygiene**: Preserved `r10` 30 FPS performance (`r38` 720p racing `game:0=32%`, `tx(hf=0)`, `m=0`, zero `progcache_missing.bin`; `r40` 1080p `1920x1080`, `Core0 main frame: work=8.08–8.72 ms/f`, `tx(hf=0)`, `m=0`, zero `progcache_missing.bin`).
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r11-deko3d-visual-fixes\` (remember to copy BOTH `mcdub3remix-nx-eur.nro` AND updated `shaders/mc3dub.dkpk`!).

### 2026-12-29 — `r12-deko3d-pressback-fix` (`PRESS BACK` HUD Stuck Edge & Thin Black Border)
- **User report on `r11-deko3d-visual-fixes`** (Tokyo Cruise Switch video `media_1798550955559_19ffe546.mp4` + `35x112` left-edge crop `media_1798550955538_cf1d2abd.png`):
  - The blue `PRESS BACK` UI indicator does not disappear completely after sliding out (its rounded blue/white edge stays permanently visible at `x = 0..7`), and a sharp 1 px thin dark vertical border line appears 13 px to its right (`x = 19`).
- **Root causes diagnosed (RenderDoc `r46_rdc_pb_stuck\capture_01_frame3066.rdc`, event `7756` + lifted `hudIndicator`/`hudSprite` code)**:
  1. **Stuck blue/white edge (`src/games/remix/recomp_fast_nx.c`: `sub_000D0AF0`, `sub_000D1010`; `tools/opt_gen_nx.py`)**:
     - `ev=7756` (`128x64 BC1_UNORM` texture `hud_messageOn_%s_x`, `u_m = Identity`) had raw vertices `x = [-117.0 .. +11.0], y = [61.0 .. 125.0]` even after slide-out finished (`state == 0`, `m_Showing == 0`).
     - Lifted `hudIndicator::OnLayout` (`sub_000D0AF0`) and `hudElement::OnLayout` (`sub_000DC230`) anchor via `sub_000B7080` against the 5% CRT safe-zone margin (`screen_w / 20 = 36` in `720x480`), putting `active_x = +76` (`x = [+12..+140]`, leaving an awkward gap on its unbordered flat left edge) and `inactive_x = -53` (`x = [-117..+11]`, leaving the right 11 px poking onto 0%-overscan LCD screens where a 2005 CRT bezel hid `x < 36`).
     - Lifted `hudIndicator::Draw` (`sub_000D1010`) checked only `enabled (+0x28)` and never checked `m_Showing (+0xD0)` or `state (+0x54: 0=INACTIVE, 1=DELAY)`, redrawing the dismissed badge at `inactive_x` every frame forever.
     - **Fix**: Wrapped `sub_000D0AF0` and `sub_000D1010` via `tools/opt_gen_nx.py` + `src/games/remix/recomp_fast_nx.c` (`MC3_HUD_INDICATOR_FIX=1`, set `0` to disable): shifts left-edge indicators flush with the left screen edge when active (`act_x 76 → 63`) and completely off-screen when inactive (`in_x -53 → -66`, right edge `<= -2`), and skips `hudIndicator::Draw` when `!enabled || !m_Showing || state <= 1` (covering both `0x00010000..0x07FFFFFF` and `0x80000000..0x87FFFFFF` Xbox heap ranges).
  2. **Thin black vertical border line at `x = 19` (`src/games/remix/recomp_fast_nx.c`: `sub_000C4C90`, `sub_000C4A30`; `xboxrecomp/src/nv2a_dk/dk_state.c`)**:
     - RenderDoc `PixelHistory(19, 133)` on `ev=7756` showed `sh = (0.068, 0.128, 0.159, 0.191)` (`19.1%` of `col 0` opaque blue `(90, 170, 214, 255)` blended with `80.9%` transparent `col 127` `(0, 0, 0, 0)`), which under `SrcAlpha/InvSrcAlpha` darkened the background by ~19% across the exact vertical height of the pill (`y = 6..57` in texture space).
     - `hud_messageOn_*` lacks D3D clamp bits in its texture flags (`tex + 0xC`), so `sub_002D3130` bound `U=Repeat, V=Repeat` with `u1 = 1.000`. At native 1× Xbox resolution, pixel centers stop at `127.5/128` (zero wrap); at `scale > 1.0` (720p `1.5×`, 1080p `2.25×`), the rightmost pixel center crosses `127.5/128` (`127.69/128` at 720p) and bilinear-wraps into opaque `col 0`.
     - **Fix**: Set `tex->flags |= 0x00010001u` (`bit0 = CLAMP_U`, `bit16 = CLAMP_V`) on non-tiled `[0..1]` `hudSprite` draws (`sub_000C4C90` / `sub_000C4A30`) and `hudIndicator`. Also updated `dk_conv_wrap(5)` in `dk_state.c` from `DkWrapMode_Clamp` to `DkWrapMode_ClampToEdge` to match `nv2a_gl.c:1846`.
- **Verification (`r50_r12_tokyo_verify`, 720p handheld Tokyo Cruise, 115 frames)**:
  - Log confirmed `[HUD] indicator 0x831E6080 layout fixed: in_x -53->-66 act_x 76->63 (sz=128)`.
  - Open (`tokyo_091319ms..095876ms.png`): `PRESS BACK` sits flush at `gx = 0` (`x = [0..204]`), zero floating gap, and pixel diff vs dismissed at the quad right edge (`dx = +11..+19`) measured **`avg_dR = +0.00 (min=0, max=0)`** — zero thin black border line.
  - Sliding out (`tokyo_096263ms.png`): slides smoothly off the left edge with **`avg_dR = +0.00 (min=0, max=0)`** at `dx = +11..+19`.
  - Dismissed (`tokyo_096635ms..128395ms.png`): **`edge0_25 = 0`** (0 blue/white pixels, 0 dark border pixels), crisp Tokyo Cruise HUD/minimap/signs, crisp Rockstar Games boot logo (`boot_logo_021s.png`), `mc3dub.dkpk` unchanged (199 modules, `351.8 KiB`), zero `progcache_missing.bin`.
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r12-deko3d-pressback-fix\`.

### Next Steps
- Test `build\r12-deko3d-pressback-fix\` on real Nintendo Switch hardware (if updating from `r10` or earlier, also copy `shaders/mc3dub.dkpk`; from `r11`, `mc3dub.dkpk` is unchanged): verify `PRESS BACK` slides in flush with the left edge, has zero thin black borders while open or sliding, and disappears completely on slide-out while keeping `r10`/`r11` locked-30 FPS and visual fixes.

### 2026-12-30 — `r13-deko3d-rebrand` (NRO Title, Author, Icon, Folder & GitHub Repo Rename)
- Renamed NRO hbmenu/NACP metadata (`CMakeLists.txt`, `switch/app.env`, `config/remix/app.env`):
  - Title: `"Midnight Club 3 (Xbox recomp)"` → `"Midnight Club 3: DUB Edition Remix"`
  - Author: `"mcdub3remix-nx"` → `"Laure Ladastra, EN07Z"`
  - Icon: embedded user-provided cover artwork converted via `tools/app_icon.py switch` to a bare `256×256` baseline JPEG (`57,111 B`, gitignored under `assets/cover-art-remix.jpg`).
- Renamed Switch game folder from `mcdub3remix-nx` to `mc3remix-nx` (`CMakeLists.txt`, `config/remix/app.env`, `config/remix/game.env`, `switch/build.sh`, `src/mc3_func_prof.c`, `nv2a_dk.c`, `README.md`, `CONTRIBUTING.md`, `tools/save_sync.py`, `tools/dk_shaders.py`, `.github/workflows/switch-release.yml`). `MC3_APP` stays `mcdub3remix` so `mcdub3remix_env.txt` and `mcdub3remix_log.txt` remain compatible.
- Renamed GitHub repository from `EN07Z/mc3dub-nx` to `EN07Z/mc3remix-nx` and updated local `origin` remote URL.
- Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r13-deko3d-rebrand\switch\mc3remix-nx\mc3remix-nx-eur.nro`.

### 2026-12-31 — `r23-deko3d-svbo-fix` (Random Screen-Space Geometry Artifacts, Canonical Shader Pack & Dedicated `vi:u` VSync)
- **User reports on `r22-deko3d-framepace-fix`** (two real-Switch 720p gameplay videos + 38-minute Switch log `mcdub3remix_log.txt`):
  1. **Video 1 (`2026123101001301_c.mp4`, 300 frames)**: 21 glitched frames (`f=36..103`) flashed monochrome additive radial stripes radiating from `(0, 3)` with `U(x, y) = 5.478 * x / (y - 3)` — pixel peaks at `y=160` stayed locked to `[120, 149, 177, 205, 232, 261, 289, 317]` within 1 px across all 17 tested glitched frames regardless of speed/camera angle (170 MPH straight, 120 MPH drifting, 5 MPH facing a wall; exact `2.0×` additive stacking on `f=49`), drawn after 3D world and beneath HUD.
  2. **Video 2 (`2026123103024600...mp4`, 97 frames)**: on `f=30..31` and again 54 frames later on `f=84..90`, a giant translucent reddish-brown polygon with two razor-sharp straight edges meeting at `(0, 440)` (`(0,440)→(530,0)` and `(0,440)→(980,720)`) stayed **100% pixel-frozen in screen space** across 60 frames while driving 150 MPH down Mission Beach, drawn under the HUD.
  3. **38-minute Switch log**: also flagged `MISSING SHADER key=0x4198cb199bf239b8 stage=VS` (`RChm`) + 9 missing FS keys (including `0xbcf8040bab908957`), 12 SVBO bank flips (`f=12`), and `[switch] hardware VSync unavailable (open=0x1272 ev=0xE72)` on real Horizon OS.
- **Root causes diagnosed (quantitative frame forensics + live `memcmp` audit in Ryujinx `r23_svbo_audit2`)**:
  1. **Five Static VBO Cache (`svbo_lookup_or_upload`) stale-vertex bugs causing BOTH videos' artifacts (`xboxrecomp/src/nv2a_dk/nv2a_dk.c`, `nv2a_backend.h`, `nv2a_pb_exec.c`)**:
     - `svbo_lookup_or_upload()` cached `s_gpu.inline_buf` (`s_gpu.inline_active == 1`), even though `nv2a_pb_exec.c:3353` reuses the single host `&s_gpu.inline_buf[0]` pointer for EVERY inline/immediate draw (all `XYZRHW` glow/flare/smoke billboards, 1536-byte light streaks, HUD/UI draws). Once any static inline draw of size `N` reached `stable_frames >= 4`, later dynamic inline draws of the same size in the same frame skipped hashing (`last_frame == g_dk.frame_id && stable_frames >= 4`) and rendered the first draw's frozen screen-space vertices under the second draw's shader/stride/texture (`tex_15053` `U=0,V=0 REPEAT` in Video 1; translucent polygon in Video 2).
     - Sparse 8-qword `svbo_hash8` (64 B out of up to 512 KiB) missed vertex mutations — caught red-handed live in `r23_svbo_audit2` (`[SVBO-STALE-HASH]` on consecutive frames `f=1868` & `f=1869`, `bytes=1632, stride=24, stable=0→1, xf=1, tex0=0x828CFA00`).
     - Same-frame skip ignored `b->vtx_epoch` (mid-frame guest semaphore/notify updates) and SVBO slot lookup omitted `stride` (allowing stride aliasing).
     - `svbo_need_reset` called `memset(g_dk.svbo, 0)` on every bank flip (`f=12` in the 38-min Switch log), wiping `is_dynamic = 0` so mutated dynamic/inline buffers repeatedly re-entered SVBO.
  2. **Maxwell 128 B L2 cache-line straddling across `cmdbuf_flush_midframe()` (`nv2a_dk.c`)**: `svbo_off` and `upload.off` were 16 B aligned (`CpuUncached | GpuCached`) without aligning past a 128 B cache line or invalidating GPU L2 between split command lists.
  3. **Spurious + genuine missing shaders (`dk_pack.h`, `tools/dk_emit.c`, `tools/dk_shaders.py`, `nv2a_dk.c`)**: 64 previously cached `ProgRec`s carried stale non-zero register words in inactive combiner stages `i >= nst` causing false FS key misses; 7 XBE `0x2078` VPs (including `RChm`, identical `USA=19 EUR=19 diff=0`) were absent from `progcache.bin`; `0xbcf8040bab908957` was captured live in `r23_svbo_audit2/progcache_missing.bin`.
  4. **Real-Switch `viGetDisplayVsyncEvent` `open=0x1272 ev=0xE72` (`src/switch_nx.c`)**: libnx's `__nx_win_init()` already opens `"Default"` on the shared VI session with a non-zero `display_id` on real Horizon OS, so probing `display_id = 0..1` returned `0xE72`.
- **Fixes implemented (100% pixel-identical)**:
  1. **SVBO hardening (`nv2a_backend.h`, `nv2a_pb_exec.c`, `nv2a_dk.c`)**:
     - Added `uint8_t is_inline` to `Nv2aRawBatch` (`rb.is_inline = (uint8_t)(s_gpu.inline_active != 0)`) and excluded `b->is_inline` and `b->vtx_epoch == 0` from SVBO completely (always streamed via triple-buffered `upload` ring).
     - Replaced `svbo_hash8` with 4-way unrolled full-buffer 64-bit `svbo_hash_full` (for `bytes <= 4096` AND all 4 probation frames of larger VBs) + 64-point odd-stride `svbo_hash_samp` (for proven-static `> 4096` VBs).
     - Keyed SVBO by `(ptr, bytes, stride)`, gated same-frame fast hits on `last_frame == g_dk.frame_id && last_epoch == vtx_epoch && stable_frames >= 4u`, and added a persistent 2048-slot `svbo_dyn[]` blacklist that survives `svbo_need_reset` bank flips.
     - Aligned `svbo_off` to `128u`, aligned `upload.off` to `256u` in `cmdbuf_flush_midframe()` with `dkCmdBufBarrier(g_dk.cb, DkBarrier_None, DkInvalidateFlags_L2Cache)`, and kept zero-overhead optional `RECOMP_DK_SVBO_AUDIT=1` live verification.
  2. **Canonical `Nv2aPshKey` + 381-module `mc3dub.dkpk` (`dk_pack.h`, `tools/dk_emit.c`, `tools/dk_shaders.py`, `nv2a_dk.c`)**:
     - Added shared `dk_canonicalize_psh_words(uint32_t w[37])` zeroing unused stages `i >= nst`, masking `shader_program &= 0xFFFFFu`, and masking `other_input` to stages 2/3 using modes 15/16.
     - Supported VS-only `ProgRec` seeds (`rec.pk.control == 0xFFFFFFFFu`) in `tools/dk_emit.c` and compiled all 7 missing XBE `0x2078` VPs (including `RChm`) + live-captured `0xbcf8040bab908957` into **`mc3dub.dkpk` = 381 DKSH modules (`488,448 B` / `477.0 KiB`, 0 failures)**.
     - Hardened `fixed:fs_fallback` with branchless projective `vT0.w` divide and branchless 3-bit alpha-test.
  3. **Dedicated `vi:u` HW VSync session (`src/switch_nx.c`)**:
     - Added `vsync_open_dedicated_vi()` / `vsync_close_dedicated_vi()` opening an independent `vi:u` → `GetDisplayService(cmd 0)` → `OpenDisplay("Default", cmd 1010)` → `GetDisplayVsyncEvent(cmd 5202)` session (independent of libnx's shared VI session, clean `CloseDisplay(1020)` teardown, fallback to libnx `vi` only if `vi:u` fails).
- **Build & Live Verification (`r23_verify_fixed`, 131s San Diego Ordered Race with `RECOMP_DK_SVBO_AUDIT=1`)**:
  - Built `mc3remix-nx.nro` (`33,476,431 B`, SHA-256 `091bf2f76a108cf06e7da4246877e34d18ea2bbb22fab32afd14dc8e479a04a6`, 0 new warnings) and `mc3dub.dkpk` (`488,448 B` / `477.0 KiB`, 381 modules, SHA-256 `154a290867182ed56eb21556447ed80a79725f01fe3e96a857023056200cfc7e`).
  - ELF / `build.ninja` audit: links `-ldeko3d` only (**0** Mesa, EGL, GL, or `drm_nouveau` libraries; `dkDeviceCreate` and `nv2a_dk_install` strongly linked).
  - Live Ryujinx verification (`r23_verify_fixed`):
    - `[switch] hardware display VSync lock active (vi:u disp=0, Core 2 prio 0x2A)`
    - `[DK] loaded shader pack sdmc:/switch/mc3remix-nx/shaders/mc3dub.dkpk: 381 modules (477.0 KiB), fallbacks=1/1`
    - **`[SVBO-AUDIT] total stale_svbo=0 stale_vcache=0`** across the entire 131s race (`118k–137k` SVBO hits/5s, `f=2` bank flips).
    - **`m=0` missing shaders** (`sh=105/381 m=0`, no `progcache_missing.bin`), `pace=33.3(31.2/33.5/35.4 j=0)`, zero `[DK-DBG]` errors, zero GPU faults/drops.
    - Visually inspected `05_race_start.png`, `06_drive_02.png`, `06_drive_05.png`, `06_drive_08.png`: spotless 720p San Diego racing (zero radial stripes, zero frozen polygons, clean HUD/signs/headlights/reflections).
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r23-deko3d-svbo-fix\` (NOTE: users must copy **BOTH `mc3remix-nx.nro` AND `shaders/mc3dub.dkpk`**) and updated `mc3remix-nx-installer/release/`.

### 2026-12-30 — `r22-deko3d-framepace-fix` (30 FPS Microstutter Elimination & Music Loudness Audit)
- **User report**:
  1. `"port has some microstutters during gameplay on Nintendo Switch, while maintaining stable 30 frames per second"`
  2. `"some of the driving/racing music sound more silent compared to the rest (ignore if the issue isn't real)"`
- **Root causes diagnosed & fixed for Issue #1 (100% pixel-identical)**:
  1. **Per-second `MC3_REALTIME` physics surges (`src/games/remix/recomp_manual.c`)**:
     - `MC3_REALTIME=1` (ON by default in `config/remix/game.h:30`) scaled `dt` whenever a single frame arrived `> 1.1 * f` (`36.7 ms`). Baseline telemetry (`r22_diag_sd`) proved this tripped **every single second** at a locked `30.0 FPS` (`step 0.0333 .. 0.0420 (mean 0.0355) s`), injecting sudden `+11%..+26%` single-frame physics/camera surges while the compensating short follow-up frame still stepped `0.0333 s`.
     - Replaced with an EMA frame-time tracker (`ema = 0.85 * ema + 0.15 * sample`, reset on gaps `> 150 ms`) that engages ONLY during sustained dips below ~26.8 FPS (`ema > f * 1.12f && real > f * 1.25f`) using smoothed `ema`. Also fixed `wma_packet()` pointer bounds check (`wma_packet_ram()`) so `MC3_WMA_TRACE=1` no longer crashes on unmapped addresses like `0x7FFFFFFF`.
  2. **59.94 vs 60.00 Hz free-running vblank beat + wait rounding (`src/switch_nx.c`, `xboxrecomp/src/kernel/kernel_bridge.c`)**:
     - Guest vblanks ran free on `VBLANK_PERIOD_US = 16683` (`59.94 Hz`), drifting `+33 µs/frame` against Switch's `60.00 Hz` LCD and crossing hardware VSync every ~15 s, while `kernel_vblank_wait_ms()` returned `1 ms` when already due and rounded up with `+999`.
     - Added Switch hardware display VSync lock (`viGetDisplayVsyncEvent` on Core 2 prio `0x2A`, cleanly attaching to libnx's open default display when `viOpenDefaultDisplay` returns `0x1272 AlreadyOpened`, opt-out `RECOMP_NX_HW_VSYNC=0`) driving `kernel_vblank_tick()` 1:1 on the hardware VSync edge, with automatic `16667 µs` (`60.00 Hz`) monotonic fallback and exact `kernel_vblank_wait_ms()` rounding.
  3. **Swap-interval `1` `2-2-3-1-2-2` VSync hold-time judder (`xboxrecomp/src/nv2a_dk/nv2a_dk.{h,c}`, `recomp_manual.c`)**:
     - Changed `RECOMP_DK_SWAP_INTERVAL` default from `1` to **`"auto"`** (locks to swap interval `2` = exact 33.33 ms per frame for MC3's 30 FPS cadence, auto-dropping to `1` only if D3D submits 4+ consecutive 1-vblank 60 FPS flips via `nv2a_dk_note_flip_vblanks`; explicit `0`/`1`/`2` overrides preserved). Added `MC3_PERF` frame-pacing telemetry `pace=p50(min/p95/max j=outliers)`.
  4. **Monolithic Static VBO Cache full-GPU stall & slot saturation (`xboxrecomp/src/nv2a_dk/nv2a_dk.{h,c}`)**:
     - Replaced monolithic 24 MiB `svbo_mem` + 3-frame `dkFenceWait` GPU pipeline drain (`svbo_need_reset`) with **2 × 16 MiB ping-pong static VBO banks** (`32 MiB`, zero GPU stall on bank flip) and bumped `DK_SVBO_SLOTS` `2048 → 4096` (previously saturated in ~5 s of 3D city driving).
  5. **`.lz4b` 2-slot cache thrashing (`xboxrecomp/src/kernel/lz4_blocks.c`) & `FLIP_STALL` wakeup rate (`nv2a_pb_exec.c`)**:
     - Expanded `.lz4b` block cache from `2 → 16` slots (dynamically capped to `<= 4 MiB / block_size`, min `4`, max `16`, lazily allocated: `16 × 256 KB` LZ4 / `8 × 512 KB` ZXC) to prevent interleaved city + music streaming SD re-reads and re-decompression hitches.
     - Relaxed `NV097_FLIP_STALL` fallback wait in `nv2a_pb_exec.c` from `1 ms → 4 ms` (`-75%` spurious Core 1 wakeups while still waking immediately on `nv2a_pb_flip_retired()`).
- **Forensic audit of Issue #2 (Driving/racing music volume — NOT a port bug, untouched per user instruction)**:
  - Decoded and measured all **121 licensed WMA tracks** in `mx.xwb` (`381,356,032 B`, size-identical EUR & USA) via `ffmpeg -af volumedetect` and full ASF header inspection: all 121 tracks have identical `WAVEFORMATEX` (`WMAv2 0x0161`, `44100 Hz`, stereo, `128 kbps CBR`, `block_align 5945`), zero ASF loudness/ReplayGain metadata, and identical `0.0 dBFS` peak, while original 2005 Xbox disc mastering mean RMS spans **`7.6 dB` (`-13.9 dB` to `-6.3 dB`, median `-9.5 dB`, p10 `-11.2 dB`, p90 `-7.9 dB`)** (quietest: `MIA_Denang -13.9 dB`, `DomRoland_Imagination -13.3 dB`, `DomRoland_Soundwall -13.3 dB`; loudest: `SoulOfMan_FoxyMoron / Logistics_ReleasePressure / Sunchase_AsWeLook -6.3 dB`, `SeanPaul_Breakout -6.4 dB`).
  - Parsed all 135 Sound records in `mx.xsb` (`15,516 B`, identical EUR & USA): all use identical `0xfe00` (`-5.12 dB`) volume and identical PlayWave mixbin bytes; `tune/audio/playlist` parses cue names only; `sub_0042B3CC` fast-path matches lifted original bit-for-bit; live APU registers (`r22_diag_sd`) confirmed identical driving music voice config (`v064`/`v066`: `rate=1.088`, `ea=1.00`, `vola=285F285F` idle / `219F219F` accel, decoded WMA `peak=32768`). Confirmed authentic Xbox disc behavior; no artificial audio gain/compressor added.
- **Build & Verification (`r22_verify2`, San Diego racing)**:
  - Built `mc3remix-nx.nro` (`33,472,335 B`, SHA-256 `eff310dea9965b49f004033ce0905aecf763fd8d33b41b51353517c1f4c442e3`, 0 warnings; `mc3dub.dkpk` unchanged from `r21`: 370 modules, `451.2 KiB`; ELF audit: 0 Mesa/GL/`drm_nouveau` libraries linked, `switch_vsync_start`/`switch_vsync_poll`/`nv2a_dk_note_flip_vblanks` strongly linked).
  - Live Ryujinx San Diego driving verification (`r22_verify2`):
    - `[switch] hardware display VSync lock active (viGetDisplayVsyncEvent, Core 2 prio 0x2A)` & `swap=2(auto)` & `D3D vblank handler: 60.0 per second`.
    - **`[TIME]` physics step during 30.0 FPS driving**: `0.0333 .. 0.0420 (mean 0.0355) s` every second (`r22_diag_sd`) → **rock-solid `0.0333 .. 0.0333 (mean 0.0333) s`** across 10 consecutive seconds (smoothly adapting to `0.0374..0.0401 s` only during a genuine 22–23 FPS dip and immediately returning to `0.0333 s`).
    - **Presentation pacing during 30.0 FPS race start (980 dr/f)**: `pace=33.3(24.3/33.6/42.3 j=2)` (p50 `33.3 ms`, p95 `33.6 ms`).
    - **SVBO cache**: `svbo=6641K(h=107978 f=1)` (>12× more hits vs `r21` `h=8705`), upload ring peak dropped `6087K → 3955K` (`-35%`), `vx=` CPU time dropped `1.67 → 1.38 ms/f`, zero stall on bank flip, `m=0` missing shaders.
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r22-deko3d-framepace-fix\` and updated `mc3remix-nx-installer/release/`.

### 2026-12-30 — `r21-deko3d-rain-gpu-opt` (Heavy Rain GPU-Bound Optimization — 100% Pixel-Identical)
- **Forensic analysis of Switch hardware capture & RenderDoc rain/dry traces**:
  - Analyzed Switch handheld footage (`2026123014271700_c.mp4`, 29.5s, 720p @ 384 MHz, San Diego rain race): `FPS 20–23`, `CPU 17–66%`, **`GPU 99%@384.0`**, while `RAM` bandwidth *dropped* to `3.04–3.46 GB/s` — confirming GPU WFI pipeline stalls plus Late-Z / fragment ALU bottlenecks rather than pure bandwidth saturation.
  - Captured live San Diego heavy rain in Ryujinx + RenderDoc (`r61_rdc_rain_real\capture_02_frame2819.rdc`, `"WEATHER: RAIN"`) alongside dry race baseline (`r37_rdc_r10\capture_01_frame5926.rdc`) and identified 6 concrete pixel-identical GPU bottlenecks:
    1. **Per-draw `DkBarrier_Fragments | DkInvalidateFlags_Image` WFI stalls (`nv2a_dk.c`)**: `99` RT barriers/frame in rain Cruise when only `10` were needed (`89` wasted WFI stalls; `150 → 23` in dry race; `~250–350` in 6-car rain races where every car draw samples the `256×256` reflection RT).
    2. **Massive rain-streak & sky Late-Z overdraw (`P16` = `7.63M` px = `8.28×` 720p)**: all 18 concentric rain cylinders (`3.75M` px = `4.07×` 720p) used `NOTEQUAL 0 + Add(SrcAlpha, InvSrcAlpha) + dw=0 + st=no-op`, and sky/world (`617K` px) used `GEQUAL 0`, forcing all `6.50M` game pixels (`35.9%`) onto Late-Z 120-op `fsa_`.
    3. **No-op hardware stencil test (`dk_state.c`)**: `544 / 678` rain draws (`10.1M` px) and `1,055 / 1,221` race draws (`7.3M` px) enabled `stencilTestEnable=1` with `Always / Keep / Keep / Keep`, inhibiting pure Maxwell Zcull fast-Z.
    4. **Combiner fragment shader ALU & branch bloat (`gl_psh.c`, `tools/dk_emit.c`)**: redundant UNORM clamps, `UIF/ELSE/ENDIF` projective `vT.w` branch, 7-branch `u_alpha_func` chain, and `u_sgn` inside every alpha-tested FS (`2,048 B`, `112–120` TGSI ops, `8–10` GPRs).
    5. **Duplicate `768×480` `zconv_pass` + `ResolveDepthValues` (`nv2a_dk.c`)**: `zconv` re-ran twice per race frame (`P07` ARGB + `P16` ABGR) and `zs->drawn_seq` bumped even on depth-read-only draws.
    6. **`fs_present_fxaa` per-pixel `u_state` & UV mapping (`tools/dk_shaders.py`, `nv2a_dk.c`)**: `921,600` redundant `u_state` fetches + per-pixel fill/flip-Y/crop/lower-clamp math every frame.
- **Pixel-identical fixes implemented**:
  1. **Per-RT barrier tracking (`xboxrecomp/src/nv2a_dk/nv2a_dk.c`)**: tracked `img_sync_seq` in `emit_barrier()` and merged `need_rt_barrier` into `sync_gpu_caches(need_full, need_rt_barrier)`; added `rb=%u zc=%u` telemetry to `nv2a_dk_prof_stats()`.
  2. **4-variant FS specialization + zero-effect alpha-test promotion (`dk_pack.h`, `tools/dk_emit.c`, `nv2a_dk.c`)**: added `fs_` (Early-Z, no discard/sgn), `fsaez_` (Early-Z + branchless alpha-test, no sgn), `fsa_` (Late-Z + branchless alpha-test, no sgn), and `fssgn_` (Early-Z + branchless alpha-test + `NV2A_SGN`); promoted `ALWAYS`, `GEQUAL 0`, and `(GREATER|NOTEQUAL) 0 + Add(SrcAlpha, One|InvSrcAlpha) + !dw + !st_wr` to `fs_` and routed remaining `!dw && !st_wr` draws to `fsaez_`/`fssgn_`.
  3. **Exact range-tracked UNORM & branchless GLSL combiner emission (`xboxrecomp/src/nv2a_gl/gl_psh.c`)**: tracked guaranteed `[0,1]` UNORM register masks across stages/final combiner, replaced projective `vT.w` `UIF` with branchless `mix/step`, and replaced the 7-branch alpha-test chain with an exact 3-bit bitmask `(u_alpha_func & cmp) == 0`. Hot rain/world FS shrunk **4×** (`2,048 B / 112 ops / 10 GPRs` → `512 B / 14 ops / 6 GPRs / 0 branches`).
  4. **No-op stencil test elimination (`xboxrecomp/src/nv2a_dk/dk_state.c`)**: disabled `ds->stencilTestEnable` when `func == Always && (wmask == 0 || Keep/Keep/Keep)`.
  5. **Single-pass hardware-swizzled `zconv` + `DiscardColor` (`nv2a_dk.c`, `tools/dk_shaders.py`)**: canonical `(mid, lo, 0, hi)` output with `EarlyFragmentTests`, `zconv_view` (ARGB) + `zconv_view_abgr` (`{Zero, Green, Red, Alpha}`), `dkCmdBufDiscardColor` on `zconv` and `movie_yuv`, and depth-write-only `if (zs && zv && g_dk.st.ds.depthWriteEnable) zs->drawn_seq = cs->drawn_seq;`.
  6. **`fixed:vs_present` + HW ClampToEdge + cold texture reuse guard (`tools/dk_shaders.py`, `nv2a_dk.c`, `dk_tex.c`)**: moved `u_state`/fill/flip-Y/crop to `fixed:vs_present` (`draw_present_rect`), replaced `clamp` with `min(p, u_rcp_max.zw)` (`fs_present_fxaa`: `4,608 B → 4,096 B` code, `407 → 339` TGSI ops, `-921.6K` tex fetches/f), and skipped `DkBarrier_Full` in `dk_tex.c` when reusing cold slots unused for `>= 4` frames.
- **Verification (`r62_rdc_rain_verify` vs `r61_rdc_rain_real`)**:
  - Rebuilt `mc3dub.dkpk` (**370 DKSH modules, `451.2 KiB`, 0 failures**, average FS size `-32.5%`: `1,734 B → 1,170 B`) and `mc3remix-nx.nro` (`33,468,239` B, SHA-256 `b2ac8828cdb8a010e208180a68b18178903805fe105ac8d45ebfe46bd5cdef06`; `mc3dub.dkpk` SHA-256 `7af78f7f5603d9cfa5a3ce1ca1a3dcf1e8c698c1b67a69d5855190953fb19ccc`; ELF audit: 0 Mesa/GL/`drm_nouveau` symbols).
  - Live San Diego heavy rain capture & RenderDoc verification (`r62_rdc_rain_verify\capture_01_frame2660.rdc`):
    - **Visual parity**: 100% pixel-identical screenshots (`02_rain_spawn.png`, `03_rain_driving.png`, `04_rain_after_rdc.png` — rain streaks, wet reflections, tire spray, headlights, signs, minimap, HUD, FXAA), `m=0` missing shaders, zero `progcache_missing.bin`.
    - **Game Late-Z pixels**: **`35.9%` (`6.50M` px) → `0.60%` (`98.7K` px) — 65.8× reduction** (all 18 rain cylinders now `ez=1` with `208`-line SPIR-V FS; only `54K` true `dw=1` cutout px remain Late-Z).
    - **No-op stencil draws**: **`544` (`10.1M` px) → `0` (`0` px) — 100% eliminated**.
    - **RT-sampling barriers**: `P05` (all 64 car draws) now runs in ONE unbroken renderpass with **0** mid-pass `vkCmdPipelineBarrier`s (`rb` down ~81% to `22.1` total image barriers/f including `zconv`, cubemap, `rt_edge_fill`, and flip; `zc = 0.99/f`, never 2).
    - **Host RenderDoc GPU duration** (even on desktop RTX): `0.618 ms → 0.496 ms` (`-20%`), with `ev=1244` confirmed binding `fixed:vs_present`.
  - Staged release at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r21-deko3d-rain-gpu-opt\` (NOTE: users must copy **BOTH `mc3remix-nx.nro` AND `shaders/mc3dub.dkpk`**).

### 2026-12-30 — `r20-deko3d-longrun-fix` (20-Minute Gameplay CPU Degradation Fixes)
- **Forensic analysis of Switch hardware capture** (`2026123006145700-542F03566F62152524680D078376F64B.mp4`, ~18 min after boot, 720p handheld 384 MHz):
  - Motion-diff across all 898 frames + Status Monitor telemetry showed `t=0..11s` at `30/30` unique frames/s (`C0 42–65%`, `C1 37–53%`, `C2 21–24%`, `GPU 79–89%@384`, `1021 MHz`, `50°C` — no thermal throttling), followed by severe slowdown at `t=21..26s` down to **`12–16 FPS`** (`67–100 ms/f`), **`C0 = 99–100%`**, **`C2` spiking `22% → 35–45%`**, while **`C1` dropped to `12–29%`** and **`GPU` dropped to `27–40%@384`** — even on an empty street with 0 opponent cars. Pinpointed 100% to time-dependent CPU/lock contention on Core 0 + Core 2.
- **Root causes fixed**:
  1. **Handle registry tombstone death spiral + self-thread mutex contention (`xboxrecomp/src/platform/win32_compat.c`)**:
     - `s_reg[65536]` (`512 KB`) marked closed handles with permanent `W32_REG_TOMB` tombstones and never compacted/rehashed; after ~20 min of handle churn, lookups and non-handle misses scanned up to all `65,536` slots under global `s_reg_lock`. Furthermore, `RECOMP_GIL_EAGER=1` called `GetThreadPriority(GetCurrentThread())` on every `gil_lock()` where worker threads return `(HANDLE)t_self_obj` and went through `obj_from()` + `s_reg_lock`.
     - Replaced `W32_REG_TOMB` with Knuth Algorithm R backward-shift deletion (zero tombstones forever) and added lock-free `t_self_obj` TLS fast paths in `GetThreadPriority`, `SetThreadPriority`, `GetThreadId`, and `QueueUserAPC`.
  2. **`g_ke_shadow[4096]` flat linear scan (twice per Ke wait/signal) (`xboxrecomp/src/kernel/kernel_bridge.c`)**:
     - Replaced the 4,096-entry linear scan under `g_ke_shadow_cs` with an 8,192-slot open-addressed hash table (multiplicative hash + backward-shift deletion + atomic `g_ke_shadow_count` zero-lock fast-reject + `BRIDGE_HANDLE_TAG` fast-reject) and removed duplicate `ke_shadow_lookup` calls in `KeSetEvent`, `KeWaitForSingleObject`, `KeWaitForMultipleObjects`, `KePulseEvent`, `KeReleaseSemaphore`, and `KeResetEvent`.
  3. **`s_handle_table[16384]` double full-table spinlock scan (`xboxrecomp/src/kernel/kernel_bridge.c`)**:
     - Added `s_handle_hwm` high-water-mark tracking + single-pass lookup/allocation (shrunk on `bridge_take_handle`) and AArch64 `yield` hints on `handle_table_lock` / `dpc_lock`.
  4. **`g_cs_table[4096]` overflow & clustering (`xboxrecomp/src/kernel/kernel_rtl.c`)**:
     - Expanded `XBOX_CS_TABLE_SIZE` 16× (`4,096 → 65,536` slots) with multiplicative hashing, full-table fast-exit, and lazy `calloc()` allocation (reducing NRO `.bss` from `47.80 MB` to `47.37 MB`, `-426 KiB` vs `r19`).
  5. **`g_heap_blocks[65536]` uncompacted zombie holes & O(N) scans (`xboxrecomp/src/kernel/xbox_memory_layout.c`)**:
     - Eliminated `size == 0` coalescing holes via `heap_insert`/`heap_remove`, switched `xbox_HeapFree` and `xbox_HeapBlockSize` to O(log N) binary search, added top-block reclaim into `g_heap_next`, and added `free_count`/`first_free` hints to both heap and contiguous allocators.
  6. **GPU image pool free-list fragmentation (`xboxrecomp/src/nv2a_dk/dk_tex.c`)**:
     - Fixed `dk_img_pool_free()` to iteratively coalesce both left and right adjacent free blocks and reclaim back into `p->off`.
  7. **Ungated `[PATH]` stderr spam (`xboxrecomp/src/kernel/kernel_path.c`)**:
     - Gated per-open `[PATH]` lines behind `RECOMP_QUIET=1`.
- **Verification**:
  - Host churn stress benchmark (`200,000` handle create/close cycles): `s_reg` lookup improved from **`299.33 ms` (`32,768.5` probes/lookup)** to **`0.0208 ms` (`0.500` probes/lookup)** — **14,391× faster**; heap allocator passed `50,000` random mixed-alignment alloc/free cycles and reclaimed cleanly to `0` blocks (`next=0x01000000`).
  - Clean AArch64 Switch build (`mc3remix-nx.nro`, `33,468,239` B, SHA-256 `5c55397644d806f3a760090b445609d0be52cde0cd3008f666540594a765014f`, `.bss` `-426 KiB` vs `r19`), staged at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r20-deko3d-longrun-fix\`.
  - 125-second live Ryujinx run (`MC3_PERF=5`): `30.0–30.2 FPS`, `0` `[PATH]` lines, `0` errors/desyncs/timeouts/waits >50 ms, clean transition into 3D flythrough.

### 2026-12-30 — `r19-deko3d-freeze-fix` (Random Mid-Race Freeze & Multi-Core ARM64 Race Fixes)
- **Forensic analysis of Switch hardware capture** (`2026123004592500-542F03566F62152524680D078376F64B.mp4`, Atlanta night race, 720p handheld 384 MHz):
  - Froze cleanly between `0:44:73` and `0:45:14`: `GPU 78% → 0%`, Core 0 `64% → 4–7%` (sleeping/polling, NOT 100% spin and NOT dead), Core 1 `39% → 1%`, Core 2 `28% → 20–22%`, RAM `3.61 → 0.87 GB/s`.
  - Audio autocorrelation on the 7+ seconds after the freeze (`max r = 0.41..0.44` across 20–4500 ms lags) proved continuous live non-repeating WMA music — ruling out GIL (`s_gil_cs`), `g_dispatch_lock`, APU, or Horizon OS deadlocks and pinpointing the freeze to D3D's GPU fence wait (`sub_004165A0` / `nv2a_pb_exec_run`).
- **Root causes fixed**:
  1. **`D3D::BlockOnTime` (`sub_004165A0`) + `nv2a_pb_exec_run` `DMA_GET` lag / live `NOP(5)` patch race / ARM64 memory ordering (`src/games/remix/recomp_manual.c`, `recomp_fast_nx.c`, `tools/opt_gen_nx.py`, `xboxrecomp/src/kernel/nv2a_pb_exec.c`, `xbox_memory_layout.c`)**:
     - `nv2a_pb_exec_run()` only updated `*dma_get` every 64 headers (up to 20–50 KB behind Core 1's actual read cursor) with plain non-atomic stores/loads, letting Core 0's `sub_004165A0_gen` patch `NOP(5)` into pushbuffer RAM already passed by Core 1 (or torn `(0x40100, 0)` on weak-ordered ARM64) and sleep permanently in `KeWaitForSingleObject(dev+0x1DCC, INFINITE)`.
     - Replaced `sub_004165A0`'s live-patch path with direct event-driven waiting (`nv2a_pb_sem_wait`, libnx `Mutex`+`CondVar` signaled with `__ATOMIC_SEQ_CST` on every `0x1D70` semaphore release; `MC3_FENCE_FIX=0` preserves original fallback).
     - Updated `*dma_get` with `__ATOMIC_RELEASE` on every header/control word in `nv2a_pb_exec_run()`, added `__ATOMIC_ACQUIRE`/`__ATOMIC_RELEASE` across `DMA_PUT`, `DMA_GET`, `PATT_COLOR0` (`0xFD400B10`), `*s_sem_va`, and `sub_00416360`/`sub_004163C0`/`sub_00416470`, and added rate-limited diagnostics before any pushbuffer desync snap.
  2. **VBlank priority-inversion stall (`recomp_manual.c`, `xbox_memory_layout.{h,c}`, `nv2a_pb_exec.c`)**:
     - `sub_0041B250` (`D3D VBlank Handler`) spun in `loc_0041B300` waiting for `PMC_INTR_0` bit 24 to clear while holding GIL + `g_dispatch_lock` at priority `0x2B` on Core 2, starving `nv2a_flag_thread` (priority `0x3B`, Core 2).
     - Called `xbox_Nv2aVblankTaken()` on entry to `sub_0041B250`, and exported `xbox_Nv2aAckNonHeld()` called from `trap_deliver_hooked` and `FLIP_STALL` wait loops.
  3. **Cross-core ARM64 non-atomic RMW on NV2A interrupt registers (`xbox_memory_layout.c`, `nv2a_pb_exec.c`, `kernel_bridge.c`)**:
     - Converted all concurrent RMWs on `PMC_INTR_0`, `PGRAPH_INTR`, `PCRTC_INTR_0`, and `0x100410` to atomic `__atomic_fetch_and`/`__atomic_fetch_or` (`_InterlockedAnd`/`_InterlockedOr` on MSVC).
  4. **Unlocked `s_handle_table` race (`kernel_bridge.c`)**:
     - Added spinlock `s_handle_lock` around `bridge_handle_token` / `bridge_take_handle` and atomic load/store in `bridge_read_handle` / `bridge_resolve_handle` (previously unsynchronized when called with GIL suspended).
  5. **`irql_transition` dispatch ownership ordering (`kernel_hal.c`)**:
     - Published `t_dispatch_held = 1; xbox_kernel_busy(1);` BEFORE `xbox_gil_resume(gil)` so `gil_lock()` immediately prioritizes dispatch holders.
  6. **`bridge_RtlTryEnterCriticalSection` split shadow table (`kernel_bridge.c`)**:
     - Removed separate `g_try_cs` table and routed ordinal 306 to `xbox_RtlEnterCriticalSectionIfFree()` sharing `kernel_rtl.c`'s `g_cs_table`.
- **Verification**:
  - Clean AArch64 Switch build (`mc3remix-nx.nro`, `33,468,239` B, SHA-256 `a6e119f65d5670f5707c5f4d6456b82da5959dad8f3ea69fd4f5911b0ad89e12`), staged at `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r19-deko3d-freeze-fix\`.
  - 145-second live Ryujinx run (`MC3_PERF=5`) through `rockstar.bik`, `sdlogo.bik`, `mc3intro.bik`, loading screen, and live 3D city flythrough with WMA music: `30.0 FPS`, `1,121 dr/f`, `D3D vblank handler: 60.0/s`, `main thread: 1% GIL wait (0 waits >50 ms)`, timer GIL wait `3 ms/s`, zero desyncs/stalls/timeouts across 3,558 flips and >3,072 NOP traps.
  - Web installer `mc3remix-nx-installer/release/` + `manifest.json` updated and verified against both EUR and USA extracted discs (`test/verify_installer.mjs`).

### 2026-12-30 — `r18-deko3d-ctrl-flip` (Default Driving Face-Button Flip `A↔B`, `X↔Y`)
- Wrapped `sub_00269720` (`ControllerMaps::Load`) and `sub_00276940` (`ControllerMap::SetDefault`) in `src/games/remix/recomp_fast_nx.c` (and added to `tools/opt_gen_nx.py`) to flip `dev == 6` face buttons (`0x40 ↔ 0x20` [A↔B], `0x80 ↔ 0x10` [X↔Y]) across driving action slots (`0..26`, `35..39`) while leaving `POPUP_*` (`27..34`) and menu controls on Switch `A=Accept / B=Back`. Controlled by `MC3_DRIVE_FLIP_FACE` (default ON unless `RECOMP_PAD_LAYOUT=position`).
- Verified live in Ryujinx (`r57_r18_ctrl_flip`): `[CTRL] flipped driving A<->B, X<->Y across 6 presets (preset0: HB=0x20 WX=0x40 NITRO=0x10 LB=0x80)`.
- Rebuilt `mc3remix-nx.nro` (`33,468,239` B, SHA-256 `27b81cce43ecb92664d8578be0df26c79d83c15876416b7ffcbcdce461d7eb3c`), staged `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r18-deko3d-ctrl-flip\`, and updated `mc3remix-nx-installer/release/`.

### 2026-12-30 — `r17-deko3d-lang-fix` (Multi-Language `RECOMP_LANGUAGE` Fix)
- Diagnosed `!!SS_CreateNewSavegame!!` / `!!ACCEPT!!` / `!!BACK!!` when `RECOMP_LANGUAGE=fr/de/es/it`: `sub_003262C9` (`XGetVideoStandard`) queries `ExQueryNonVolatileSetting(0x103 /* XC_FACTORY_AV_REGION */)` which was unhandled and returned `0`. `sub_002D2410` requires `XGetVideoStandard() == 3` (`PAL_I`) to set `MEM8(0x559960) = 1` and load all 5 `mcstrings_x` tables (`0..4`), while `sub_00268C90` still selected the non-English index from `XC_LANGUAGE`.
- Added `XC_FACTORY_AV_REGION` (`0x103`) to `xboxrecomp/src/kernel/kernel.h` and `kernel_xbox.c`: returns `XC_FACTORY_AV_PAL_I` (`0x00800300`) + `XC_VIDEO_FLAGS_PAL_60Hz` (`0x00400000`) whenever `RECOMP_LANGUAGE` is non-English (or `RECOMP_PAL=1`), keeping full 60 Hz (`0x3C`) / 30 FPS timing while loading all 5 languages (and keeping NTSC-M in default English).
- Visually verified in Ryujinx (`r55_r17_lang_fr_menu`, `r56_r17_lang_fr_save`) with `RECOMP_LANGUAGE=fr`: crisp French legal text & title screen (`"APPUYER SUR START POUR COMMENCER"`) at `30.01 FPS`.
- Rebuilt `mc3remix-nx.nro` (`33,464,143` B, SHA-256 `345efb2d3b5c41690395a4cdda617ac468a9ce85414c856b208dc73333f78837`), staged `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r17-deko3d-lang-fix\`, and updated `mc3remix-nx-installer/release/`.

### 2026-12-30 — `r16-deko3d-usa-universal` (Universal PAL Europe + NTSC-U USA NRO)
- Audited USA Remix ISO (`C:\Users\Aykhan\Documents\recomps\mc3dub\game\Midnight Club 3 - DUB Edition Remix (USA).iso`): exact match to `config/remix/xbe_editions.h` (`0xb9644e6610d2f14a`), all 35 XBE sections identical in size/VA, only 1 code byte difference (`0x001525FC: ja -> jae`, already lifted with `g_recomp_xbe_variant == 1` in `recomp_0024.c`), 19 `.rdata` bytes (PE link timestamp + PDB GUID), and all 908 disc files identical in path and size.
- Updated `src/main.c` (`game_main()`) to probe `game-<MC3_PACKAGE_EDITION>/`, `game/`, and every edition in `MC3_XBE_EDITIONS` (`game-eur/`, `game-usa/`) so one universal `mc3remix-nx.nro` (`MC3_PACKAGE_EDITION="universal"`) runs both PAL Europe and NTSC-U USA discs without `MC3_GAME_DIR` overrides.
- Verified live in Ryujinx (`r52_r16_usa_lz4b_smoke` and `r53_r16_usa_assets_lz4b`): `mc3remix-nx.nro` auto-detected `sdmc:/switch/mc3remix-nx/game-usa/default.xbe`, logged `disc: edition usa, branch variant 1`, transparently opened `.lz4b`-compressed `assets_x.dat` (LZ4 v1) and `audio/XStreams/dx.xwb` (ZXC v2) with `STATUS_SUCCESS`, played intro movies via native FFmpeg, and reported zero missing shaders.
- Staged `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r16-deko3d-usa-universal\switch\mc3remix-nx\mc3remix-nx.nro` (`33,464,143` B, SHA-256 `62facd26b0aa191bf1f68c266959b76afd0ba70e895cce92d18a774984ce6d27`) and updated `mc3remix-nx-installer` to ship universal `mc3remix-nx.nro`.

### 2026-12-30 — `r15-deko3d-lz4b` (Optional `.lz4b` Game File Compression)
- Added transparent `.lz4b` block-compressed reader (`xboxrecomp/src/kernel/lz4_blocks.{h,c}`, `zxc_nx_compat.h`, and vendored LZ4 1.10.0 BSD 2-Clause + ZXC 0.15.0 BSD 3-Clause sources under `xboxrecomp/src/kernel/thirdparty/`), matching `rr6-nx` / `rr6-nx-installer` (`RXLZ4BLK` v1 LZ4 / v2 ZXC, `RXLZ4END` footer).
- Hooked `.lz4b` transparently into `kernel_file.c` POSIX backend (`NtCreateFile`, `NtReadFile`, `NtClose`, `NtQueryInformationFile`, `NtSetInformationFile`, `NtQueryFullAttributesFile`, `NtQueryDirectoryFile`) and `kernel_path.c` (`fix_case()`). Uncompressed siblings always win when present.
- Rebuilt `mc3remix-nx-eur.nro` (`33,464,143` B, +88 KB, SHA-256 `0c69cccba32a945d123fd29e23e80ea48840b263fbb3da5d27c01e08cd43c2e1`), staged `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r15-deko3d-lz4b\`, updated `mc3remix-nx-installer/release/` and Ryujinx SD folder.
- Added multi-worker **Compress game files (`.lz4b`)** option (on by default) to `mc3remix-nx-installer` (`lib/lz4b.js`, `pack_worker.js`, `wasm/lz4.*`, `wasm/zxc.*`, `index.html`, `app.js`, `NOTICES.md`, `README.md`), benchmarked on `game-remix-eur` (saves ~1.3 GB).

### 2026-12-30 — `r14-deko3d-v1.0.0` (Version `1.0.0` & Web Installer)
- Bumped `.nro` version from `0.0.1` to `1.0.0` (`CMakeLists.txt`: `MC3_VERSION`, `MC3_SWITCH_VERSION`; `config/remix/app.env`: `APP_VERSION="1.0.0"`), rebuilt `mc3remix-nx-eur.nro` (verified NACP Title `"Midnight Club 3: DUB Edition Remix"`, Author `"Laure Ladastra, EN07Z"`, Version `"1.0.0"`, `57,111 B` icon), and staged `C:\Users\Aykhan\Documents\recomps\mc3dub\build\r14-deko3d-v1.0.0\`.
- Created standalone browser web installer repository `EN07Z/mc3remix-nx-installer` (following `juiced2-nx-installer` and `itc-nx-installer`, GPL-3.0) with XDVDFS ISO/folder reading, exact `XBEH` + 64-bit FNV-1a EUR/USA edition validation, precompiled `shaders/mc3dub.dkpk` bundling, and streamed ZIP64 downloads via Service Worker (`test/verify_installer.mjs` passed against real extracted EUR disc).
- Updated `README.md` with live GitHub Pages web installer links (`https://en07z.github.io/mc3remix-nx-installer/`).
- Extended playthrough (career progression, Atlanta/Detroit/Tokyo, rain, garage customization) to capture any remaining `ProgRec`s via `progcache_missing.bin` into `mc3dub.dkpk`.
- Complete remaining optional parity items (`hd_pack` background upload hook, `RECOMP_GL_UI_SCALE`, `RECOMP_GL_DUMP` / F12 frame dumps, and removing `MC3_VULKAN` from Switch build options once signed off).

