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

### Next Steps
- Test `build\r3-deko3d-fix\` on real Switch hardware (title takeover, Hold R on a game); if it still crashes, resolve `[CRASH] exception ... elf +0x...` from `mcdub3remix_log.txt` against `build\r3-deko3d-fix\debug\mcdub3remix-nx-eur.elf`.
- Isolate and eliminate the faint 1-pixel white dots on `mc3intro.bik` (`MC3_MOVIE_HD=0` / `RECOMP_GL_FXAA=0`).
- Extended playthrough (menus, flythrough, garage, races, rain, career loading, headlights) to capture all game `ProgRec`s into `progcache_missing.bin` and rebuild `mc3dub.dkpk`.
- Build GL comparison NRO (`GL=1`) and diff boot/movie/menu/race/headlight frames side-by-side via RenderDoc (`tools/rdc_run.ps1`).
- Complete remaining `nv2a_dk` parity items: mipmap chain generation, `hd_pack` background upload hook, `RECOMP_GL_UI_SCALE` pass invocation, `RECOMP_GL_THREAD` async queue, `RECOMP_GL_DUMP` / F12 frame dumps, cube-map 6-face uploads, `dk_surf` surface reuse/eviction, and remove `MC3_VULKAN` from Switch build options once Deko3D parity is signed off.
- Package NRO + `shaders/mc3dub.dkpk` + `renut.toml`-style settings file + test notes (+ web installer once gameplay is validated) and measure real console FPS with `MC3_PERF`.

