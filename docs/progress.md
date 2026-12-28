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

### Next Steps
- Extended playthrough (menus, flythrough, garage, races, rain, career loading, headlights) to capture all game `ProgRec`s into `progcache_missing.bin` and rebuild `mc3dub.dkpk`.
- Build GL comparison NRO (`GL=1`) and diff boot/movie/menu/race/headlight frames side-by-side via RenderDoc (`tools/rdc_run.ps1`).
- Complete remaining `nv2a_dk` parity items: mipmap chain generation, `hd_pack` background upload hook, `RECOMP_GL_UI_SCALE` pass invocation, `RECOMP_GL_THREAD` async queue, `RECOMP_GL_DUMP` / F12 frame dumps, cube-map face uploads, `dk_surf` surface reuse/eviction, and eliminate early `return;` in `fs_present_fxaa` to silence Ryujinx's `Shader instruction Pret is not implemented` warning.
- Remove `MC3_VULKAN` from Switch build options once Deko3D parity is signed off.
- Package NRO + `shaders/mc3dub.dkpk` + `renut.toml`-style settings file + test notes (+ web installer once gameplay is validated) and measure real console FPS with `MC3_PERF`.

