<p align=center><img src="logo.png" alt="Midnight Club 3: DUB Edition Remix" width="420"></p>

<h1 align=center>Midnight Club 3: DUB Edition Remix: Nintendo Switch port</h1>

<p align=center><b>mc3remix-nx 1.0.0</b> · <a href="https://en07z.github.io/mc3remix-nx-installer/">web installer</a> · <a href="https://github.com/EN07Z/mc3remix-nx-installer">installer source</a></p>

An unofficial native port of the original Xbox game **Midnight Club 3: DUB Edition Remix** (Rockstar San Diego / Rockstar Games, 2006), made by static recompilation with [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) and drawn by a native [deko3d](https://github.com/devkitPro/deko3d) renderer on Nintendo Switch (no Mesa, EGL, OpenGL, or Vulkan). No emulator.

This repository contains no game files. You need your own copy of the original Xbox disc.

## Playing it on the Switch

1. Open the web installer: **https://en07z.github.io/mc3remix-nx-installer/**
2. Choose your original Xbox disc — **PAL Europe** or **NTSC-U USA** (`.iso` / `.xiso` image or extracted folder with `default.xbe`, `assets_x.dat`, `banks.dat`, and `video/`), then press **Create mc3remix-nx.zip**. Everything runs in your browser; your game files stay on your computer.
3. Extract `mc3remix-nx.zip` to the root of your SD card (it creates `switch/mc3remix-nx/` with the universal `mc3remix-nx.nro`, `shaders/mc3dub.dkpk`, `mcdub3remix_env.txt`, and your game files).
4. Launch `mc3remix-nx.nro` via **Title Takeover** (hold **R** while opening an installed game), not applet mode — or in **Sphaira** find the game, press **X** → **Install Forwarder**, set **Address Space** to **39-bit**, choose **Create Forwarder**, and start it from the Home Screen.

**Updating from an earlier build:**
- **Universal NRO (`r16`+):** `mc3remix-nx.nro` runs both PAL Europe and NTSC-U USA discs from `game/` (and selects the USA branch variant `0x001525FC` at runtime; older `game-eur/` / `game-usa/` folders are still detected). Delete any older `mc3remix-nx-eur.nro` so hbmenu doesn't list two entries.
- **Folder rename (`r13`+ / `r16`+):** the Switch folder is `sdmc:/switch/mc3remix-nx/` (previously `mcdub3remix-nx/`), and the disc folder is now `game/` (previously `game-eur/`). Rename your existing folders to keep your saves and `mcdub3remix_env.txt`.
- **Shader pack:** `shaders/mc3dub.dkpk` must sit next to the NRO (`381` precompiled Maxwell DKSH modules, `477.0 KiB`). Replace it whenever a release notes an updated pack (`r11`, `r21`, `r23`).
- **Saves:** Xbox profiles live in `UDATA/54540079/` inside `game/`. Original Xbox saves (`.gsx` / `.mc3`) can be imported with `make import-save` and synced over FTP with `make save-sync-down` / `make save-sync-up` (PS2 saves are not compatible).

Features:

- Locked **30 FPS** during races on real Nintendo Switch hardware (**`1280×720`** handheld with `scale=1.5` → `1365×720` square-pixel RT, **`1920×1080`** docked with `scale=2.25` → `2048×1080` square-pixel RT), live dock/undock and ReverseNX-RT reconfiguration, and official stock handheld `384 MHz` GPU tier (`0x00020004`, `RECOMP_NX_GPU_384=1`).
- **Native Deko3D Maxwell renderer** (`xboxrecomp/src/nv2a_dk/`): zero Mesa/EGL/GL/`drm_nouveau` dependencies, precompiled offline DKSH shader pack (`shaders/mc3dub.dkpk`, `381` modules, `477.0 KiB`, 4-variant Early-Z + canonical combiner keys), Maxwell Tiled Cache, `Z24S8` `HwCompression`, streaming ring UBOs, dual-bank `2×16 MiB` zero-stall GPU static VBO cache, native 2D mipmaps & 6-face dynamic reflection cubemaps, FXAA Console + CAS sharpening, and `3×12` (72-tap) steady 4:3 auto-fill.
- **Core 0 AArch64 native optimizations** (`src/games/remix/recomp_fast_nx.c`, `tools/opt_gen_nx.py`): fixed `x27`/`x28` register ABI trampoline (`0` `mrs tpidrro_el0` reads in hot paths), `53` `-O3 -ffp-contract=off` native C/NEON overrides (`~39%` of Core 0 self time), `871` inlined `_ftol2`/`cvttss2si` call sites, `11,167` stripped `RECOMP_PREEMPT()` sites, Cortex-A57 `.text.hot` packing (`484` top racing & timer-DPC functions), dedicated 3-core pinning (`RECOMP_NX_PIN=1`), and directed 16-slot GIL condvars (`28.06 MB` `.text`, `33.3 MB` NRO).
- **SaltyNX overlay compatibility** (`src/switch_saltynx.{h,c}`): works with Status Monitor Overlay and ReverseNX-RT (`nwindowSetTransform(0)` + 1 Hz heartbeat; `RECOMP_SALTYNX=0` turns it off).
- **Native Bink video & XACT/WMA audio**: FFmpeg-decoded intro/cutscene movies with synchronized sound and GPU upscaling, plus optimized APU mixing (`4096`-entry LUT, cached LPF, `-O3`).
- **RenderDoc- & hardware-verified visual fixes**: unconditional `dk_fix_tile_size()` for mipmapped `h=32` DXT building signs (`PARKING`, Hank's `HOTEL`), full hashing for linear CPU-written intro videos (`rockstar.bik`, `sdlogo.bik`), `3×12` steady 4:3 auto-fill fixing garage Buy Vehicles car-switching zoom, minimap `SET_CLEAR_RECT` border fix, `RACE OVER` physics clamp (`MC3_MAX_DT=0.042f`), and `PRESS BACK` HUD safe-zone/edge-clamp fix (`MC3_HUD_INDICATOR_FIX=1`).
- **Optional `.lz4b` compression (`r15`+):** transparent block-compressed file reader (`xboxrecomp/src/kernel/lz4_blocks.{h,c}`, LZ4 1.10.0 + ZXC 0.15.0) — cuts ~1.3 GB off the SD card when enabled in the web installer.
- **Runtime configuration**: optional `KEY=VALUE` overrides in `sdmc:/switch/mc3remix-nx/mcdub3remix_env.txt` (full reference: [switch/mcdub3_env.example.txt](switch/mcdub3_env.example.txt)). Key defaults: `RECOMP_GL_SCALE=auto`, `RECOMP_WIDESCREEN=1`, `RECOMP_GL_SQUARE=1`, `RECOMP_GL_FXAA=1`, `RECOMP_GL_SHARPEN=0.5`, `RECOMP_PAD_LAYOUT=label`, `RECOMP_RUMBLE=1`, `RECOMP_QUIET=1`.
- Logs write to `sdmc:/switch/mc3remix-nx/mcdub3remix_log.txt` (previous run kept as `mcdub3remix_log_prev.txt`).

## Building

- [CONTRIBUTING.md](CONTRIBUTING.md): toolchain setup, lifting, building, and repository layout.
- [docs/mc3dub-notes.md](docs/mc3dub-notes.md): Deko3D port architecture, reference-port notes, release history (`r1` through `r23`), and open console checks.
- [docs/progress.md](docs/progress.md): chronological build, RenderDoc diagnosis, profiling, and verification log.
- [docs/upstream.md](docs/upstream.md): upstream toolkit and port tracking.
- [switch/mcdub3_env.example.txt](switch/mcdub3_env.example.txt): full runtime settings reference.

## Credits and license

- Rockstar San Diego / Rockstar Games — for *Midnight Club 3: DUB Edition Remix*.
- **[mcdub3-nx](https://github.com/laureladastra/mcdub3-nx)** by **Laure Ladastra** — the original *Midnight Club 3: DUB Edition (Remix)* static recompilation port
- **[xboxrecomp](https://github.com/sp00nznet/xboxrecomp)** by sp00nznet — the original Xbox static recompilation toolkit.
- **[nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw)** by antoxa2584x — Switch layer inspiration.
- **[SaltyNX](https://github.com/MasaGratoR/SaltyNX)** by MasaGratoR and **[nfsmw-nx](https://github.com/StevensND/nfsmw-nx)** by StevensND — overlay compatibility template.
- **[thug2-nx](https://github.com/ip-xc/thug2-nx)** by ip-xc, **[SpiderMan2-2004-NX](https://github.com/SantiBros/SpiderMan2-2004-NX)** by SantiBros, and **[haloce-nx](https://github.com/nx-mod/haloce-nx)** by nx-mod — Deko3D reference implementations.
- **[devkitPro](https://devkitpro.org)** / fincs (**[deko3d](https://github.com/devkitPro/deko3d)** & **uam**), **[switchbrew](https://github.com/switchbrew/libnx)**, **[FFmpeg](https://ffmpeg.org)**, and **[reNut](https://github.com/masterspike52/reNut)** / **[renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base)** (workflow and documentation structure).

The project's own code is under the MIT license ([LICENSE](LICENSE)); SaltyNX integration files carry GPL-3.0 where derived from GPL-3.0 sources; the vendored toolkit keeps its own license ([xboxrecomp/LICENSE](xboxrecomp/LICENSE), third-party parts in `xboxrecomp/LICENSES/`). No game code or data is part of this repository.

*Midnight Club* is a trademark of Take-Two Interactive / Rockstar Games. This project is not affiliated with or endorsed by Take-Two Interactive, Rockstar Games, Microsoft, or Nintendo.
