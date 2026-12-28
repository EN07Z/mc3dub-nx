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
- Writing `docs/mc3dub-notes.md`, `dk_pack.h`, `nv2a_dk.h`, `switch_egl_stubs.c`.
