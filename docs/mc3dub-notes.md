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
| `fixed:fs_present_fxaa` | FS | NVIDIA FXAA 3.11 Console (5-step) + CAS sharpen + swapchain Y-flip (4,864 B; no dead 4:3 bar loop) |
| `fixed:fs_present_fast` | FS | Fast present + CAS sharpen + swapchain Y-flip when FXAA & 4:3 bars are off (2,048 B) |
| `fixed:fs_present_bars` | FS | 4:3-to-16:9 side-fill + CAS sharpen + swapchain Y-flip for 4:3 menus/movies (2,560 B) |
| `fixed:fs_fill_steady` | FS | 1x1 black-band hysteresis pass (`RECOMP_GL_FILL_STEADY`, trimmed 72→16 taps, 2,048 B, run before `fbv` bind) |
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
- **Maxwell GPU, pipeline overlap, CPU & physics optimizations (`r8-deko3d-30fps`)**:
  - **Maxwell GPU (`nv2a_dk`)**:
    - Removed mid-frame 256-draw `dkQueueFlush()` (which triggered `Queue::postSubmitFlush` L2/Texture/Shader/Tiled-Cache flushes 7× per frame), keeping only the single pre-vblank `Nv2aBackend::flush()` before `NV097_FLIP_STALL` (`sub=300` = exact 2 submits/frame).
    - Fixed `512x512` offscreen RT scaling (`w <= 512` / `w >= 640` in `dk_surf.c`) so `0x82FE2000` stays native `512x512` (3× fewer pixels at 720p, 6.75× fewer at 1080p) and ran `zconv_pass()` at logical `768x480` (2.25×–5.4× less fillrate; saves 19 MiB VRAM at 1080p).
    - Enabled Maxwell on-chip **Tiled Cache** (`DkTiledCacheOp_Enable`, `RECOMP_DK_TILED_CACHE=1`), hardware **`Z24S8` compression** (`DkImageFlags_HwCompression`, `RECOMP_DK_Z_COMPRESS=1`) with explicit `dkCmdBufResolveDepthValues()` before `zconv_pass`, full-screen swapchain **`dkCmdBufDiscardColor()`**, split lean present shaders (`fs_present_fxaa` 4,864 B Console 5-step, `fs_present_fast` 2,048 B, `fs_present_bars` 2,560 B, `fs_fill_steady` 16 taps before `fbv` bind), a **24 MiB persistent GPU Static VBO Cache** (`svbo_mem` carved from `upload_mem`, zero net RAM cost), and 16-point static texture hashing.
    - Requests Nintendo's official stock handheld 3D GPU performance configuration (`apmSetPerformanceConfiguration(ApmPerformanceMode_Normal, 0x00020004)` = **384 MHz** vs default eco 307.2 MHz; opt-out `RECOMP_NX_GPU_384=0`).
  - **CPU, GIL, APU & physics**:
    - Replaced broadcast `s_gil_cv` with a **16-slot directed ticket condvar ring** (`s_gil_cv[16]` + `s_gil_yield_cv`), enabled **`RECOMP_GIL_EAGER=1`** by default on Switch, and expanded `kernel_call_tries_first()` to non-blocking sync/query ordinals + zero-timeout `NtWaitForSingleObject`/`KeWaitForSingleObject` fast path (cut main-thread GIL wait from **41–43% → 11–14%** and hand-overs **10,000/s → 3,800–4,300/s**).
    - Dedicated 3-core Switch pinning (`RECOMP_NX_PIN=1`): `game:0` on Core 0 (`0x3A`), `nv2a_ack_thread` on Core 1 (`0x3A`), `mcpx_apu_frame_thread` on Core 2 (`0x2C`), `kernel_timer_thread` on Core 2/0 (`0x2B`, strictly above APU to prevent GIL priority inversion), guest workers on Core 2/0 (`0x5`).
    - APU (`apu_vp.c`): 4096-entry static float `attenuate()` LUT (removes ~300k `powf`/s), skip silent `0xFFF` bins, cached pitch `exp2f` + SVF LPF coefficients, mono LPF copy, gated peak scans on `RECOMP_APU_TRACE`, `-O3` on `xbox_apu`, `xbox_kernel`, and `xbox_nv2a_dk`.
    - Inline flat `recomp_lookup_fast()` in `RECOMP_ICALL` (`recomp_types.h` / `recomp_dispatch.c`), eliminating cross-TU virtual-call lookup overhead as car count scales up.
    - Lowered default `MC3_MAX_DT` from `0.0667f` to **`0.042f`** in `src/games/remix/recomp_manual.c`, stopping MC3's car suspension spring-damper roll oscillation (`±10–15 px/frame`) on `RACE OVER` / sub-30 FPS frames.
- **Core 0 lifted AArch64 codegen & runtime overhaul (`r9-deko3d-core0-30fps`)**:
  - **Packed `RecompCpu` + 3-insn inline TLS (`xbox_memory_layout.{h,c}`, `recomp_types.h`, `kernel_bridge.c`, `kernel_rtl.c`, `recomp_trace.c`, `ohci.c`, `main.c`, `difftest.c`)**: consolidated 35 scattered `RECOMP_TLS` globals into a single 16-byte-aligned `RecompCpu g_recomp_cpu` (keeping `.tdata`/`.tbss` align 16 for libnx TLS compatibility) and moved `path[65536]` & `s_jmp[32]` to lazy per-thread heap allocations (total TLS `>68 KiB → 2.7 KiB`). On Switch AArch64, `recomp_cpu_ptr()` emits 3-insn `const` inline asm (`mrs tpidrro_el0; ldr [x,#504]; add #:tprel_lo12:g_recomp_cpu`), eliminating ALL `bl __aarch64_read_tp` calls and enabling paired `ldp`/`stp` register access.
  - **Non-volatile lifted RAM + pure `const` `recomp_mem_base()` (`CMakeLists.txt`, `recomp_types.h`)**: added `-DRECOMP_MEM_VOLATILE= -fvisibility=hidden -fno-math-errno -fno-trapping-math -fomit-frame-pointer` to Switch `MC3_GEN_FLAGS` and loaded `g_xbox_mem_offset` via `const` `adrp + ldr :lo12:` (loaded once per function even under `-fno-strict-aliasing`), while keeping explicit `volatile` on `MMIO_RD/WR*` and a `"memory"` clobber on `recomp_spin_hint()`'s `yield` asm.
  - **Localized AArch64 NEON `XMM_*` + hardware `frintn/m/p/z` (`recomp_types.h`, `tools/opt_gen_nx.py`)**: UB-free unaligned 128-bit NEON vector ops (`vaddq`/`vsubq`/`vmulq`/`vdivq`/`vbslq`/bitops/compares/zip/constant shuffle) preserving exact x86 NaN/tie-break semantics (no `-ffp-contract=fast`), 1-insn `frintn/m/p/z` + `fcvtzs` in `recomp_frndint()`/`recomp_fist()` (zero libm calls in `_ftol2`). Repeatable `tools/opt_gen_nx.py` localized `12,692 xmm* + 170 mm* + 20 esp` registers across `4,129` lifted functions and stripped `RECOMP_PREEMPT()` from `3,725` pure straight-line leaf functions (frameless ARM64 leaves).
  - **Lean `RECOMP_ICALL` + lock-free `xbox_cs_shadow()` + non-spinning fence wait (`recomp_types.h`, `recomp_dispatch.c`, `kernel_rtl.c`, `recomp_manual.c`)**: moved cold `RECOMP_ICALL` fallback to `noinline cold` `recomp_icall_resolve_slow()` and gated trace counters on `#ifdef RECOMP_ICALL_TRACE`; replaced global `SRWLOCK` on every `RtlEnter/LeaveCriticalSection` with lock-free atomic acquire/release in `xbox_cs_shadow()`; slept `200 µs` with GIL released in `fence_spin_hook()` when Core 0 finishes ahead of GPU/vblank (`MC3_FENCE_SLEEP=1`, opt-out `0`), plus added `MC3_PERF`-gated `Core0 main frame: work=... ms/f wait=... ms/f` instrumentation.
  - **Result**: `.text` shrank **−11.36 MB (−27.2%, `41,696,688 B → 30,338,096 B`)**, NRO shrank **−11.58 MB (−24.4%, `47,380,677 B → 35,801,285 B`)**, TLS shrank **25.2× (`68,272 B → 2,712 B`, align 16)**, drastically improving Cortex-A57 48 KiB L1I / 2 MiB L2 hit rate on Switch.
- **Profile-Guided Core 0 Native C/NEON Overrides, Fixed `x27`/`x28` ABI, `.text.hot` Packing & `kernel_bridge` Fixes (`r10-deko3d-30fps-locked`)**:
  - **Core 0 profiler (`src/mc3_func_prof.c`, `MC3_FUNC_PROF=OFF` by default)**: captured `75,139` active Core 0 samples across `1,452` live San Diego racing frames (`r32_prof`), saved ranked `sub_*` list to `config/remix/hot_funcs_nx.txt`.
  - **Fixed-register AArch64 guest ABI (`-ffixed-x27 -ffixed-x28`, `RECOMP_FIXED_REGS=1`, `xbox_call_guest_asm` in `xbox_memory_layout.{h,c}`, `recomp_types.h`, `main.c`, `kernel_bridge.c`, `ohci.c`, `CMakeLists.txt`)**: pins `x27 = g_xbox_mem_offset` and `x28 = &g_recomp_cpu` across all 21,374 lifted functions and `recomp_fast_nx.c` (`recomp_manual.c`/`difftest.c`/`bink_native.c` preserve `x27`/`x28` without reading them). Eliminates **all `15,885` `mrs tpidrro_el0` reloads (`→ 0`)** and **70% of `adrp` reloads (`26,785 → 8,052`)** in hot code (`146,795` direct `x27` RAM refs + `201,910` direct `x28` `RecompCpu` refs).
  - **53 Profile-Guided Native C / AArch64 NEON Overrides (`src/games/remix/recomp_fast_nx.c`, `-O3 -ffp-contract=off`, `.text.hot`, `~39%` of Core 0 self time)**: replaces `sub_004163C0` (`D3DDevice::KickOff` spin/GIL-yield loop + `xbox_nv2a_kick_put()`), `_ftol2`/`cvttss2si`, NEON matrix/vector/frustum/Euler/invsqrt (`sub_0008AB20`, `sub_0008B5D0`, `sub_0008B5F0`, `sub_00418AA0`, `sub_001A2C70`, `sub_001A2F40`, `sub_00086DE0`, `sub_002D3040`, `sub_00418C70`/`D00`), D3D8 submission/state/combiners/textures/transforms (`sub_00416DFF`, `sub_00417820`, `sub_00420280`, `sub_004201E0`, `sub_0041CC20`, `sub_0041DAF0`, `sub_00413950`, `sub_00415530`, `sub_0041DD70`, `sub_0041DCF0`, `sub_004123D0`, `sub_004137F0`, `sub_00412DB0`, etc.), MC3 texture/material/mesh/model draw loops (`sub_000E4F30`, `sub_0004F4F0`, `sub_0004FB50`, `sub_000DD480`, `sub_000DD550`, `sub_000E9360`, `sub_000E74A0`, `sub_000DCF10`), D3DX/Resource (`sub_0037F975`, `sub_0037D396`, `sub_0037C901`, `sub_004145D0`/`4610`), light lookup (`sub_0019A460`/`FCE0`), and WMA `GetBits` (`sub_0042B3CC`).
  - **Call-site inlining, preempt stripping & `.text.hot`/`.text.unlikely` packing (`tools/opt_gen_nx.py`, `recomp_types.h`)**: inlined `841` `_ftol2` + `30` `sub_0041A2C0` call sites, stripped `RECOMP_PREEMPT()` from `11,167` total non-looping/non-ICALL/non-recursive functions, placed **484** top racing & `timer`-DPC (`0x00446xxx`, `sub_000172DE`) functions in `.text.hot` (`-O3`), and moved **18,731** untouched cold functions to `.text.unlikely` (`-Os`).
  - **`kernel_bridge.c` hot-path fixes**: moved `getenv("RECOMP_KERNEL_FAST")` inside `if (on < 0)` in `kernel_call_tries_first()` and gated `GetTickCount()` behind `!xbox_log_quiet()` in `kernel_thunk_dispatch_body()` (racing `main` kernel calls `10–16 → 1–2 ms/s`).
  - **Result**: `.text` shrank further to **`28,056,560 B` (−2.28 MB vs `r9`, −13.64 MB / −32.7% vs `r8`)**, NRO to **`33,319,109 B` (−2.48 MB vs `r9`, −14.06 MB / −29.7% vs `r8`)**, TLS unchanged at `2,712 B` (align 16).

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
- `tools/opt_gen_nx.py` — Repeatable post-lift C optimizer for Switch (`work-remix/gen/recomp_0*.c`): renames 53 natively overridden functions (`_orig`), inlines `_ftol2`/`cvttss2si` call sites, localizes `xmm0..7`/`mm*`/`esp`, strips `RECOMP_PREEMPT()` from non-looping/non-ICALL/non-recursive functions, and applies profile-guided `RECOMP_HOT_FUNC` (`.text.hot`, `-O3`) / `RECOMP_COLD_FUNC` (`.text.unlikely`, `-Os`) attributes from `config/remix/hot_funcs_nx.txt`.
- `src/games/remix/recomp_fast_nx.c` — 53 profile-guided native C / AArch64 NEON implementations (`-O3 -ffp-contract=off`, `.text.hot`, fixed `x27`/`x28`) covering ~39% of Core 0 racing self time.
- `src/mc3_func_prof.c` & `config/remix/hot_funcs_nx.txt` — Optional (`MC3_FUNC_PROF=OFF`) Core 0 racing profiler and ranked 2,906-function profile table.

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
- `build\r8-deko3d-30fps\` — **199-module `mc3dub.dkpk` (346.2 KiB)** + **RACE OVER shaky-car physics fix (`MC3_MAX_DT=0.042f`)** + **official Switch stock handheld 384 MHz GPU tier (`0x00020004`, `RECOMP_NX_GPU_384=1`)** + **removed 7×/frame mid-frame GPU cache-thrashing flushes** + **native `512x512` reflection RT + logical `768x480` `zconv`** + **split lean FXAA Console / fast / bars present shaders + 16-tap `fill_steady`** + **24 MiB GPU Static VBO Cache (`svbo_mem`) + 16-point static texture hash** + **directed 16-slot GIL ticket condvars + `RECOMP_GIL_EAGER=1` + expanded non-blocking kernel fast path** + **dedicated 3-core Switch pinning (`RECOMP_NX_PIN=1`, `timer` at `0x2B` above APU `0x2C`)** + **APU 4096-entry LUT / cached LPF / `-O3`** + **inline flat `RECOMP_ICALL`** + `debug\mcdub3remix-nx-eur.elf`
- `build\r9-deko3d-core0-30fps\` — **199-module `mc3dub.dkpk` (346.2 KiB, unchanged from `r8`)** + **Core 0 lifted AArch64 codegen overhaul (`.text` −11.36 MB / −27.2%, NRO −11.58 MB / −24.4%)**: packed 16B-aligned `RecompCpu` + 3-insn inline TLS (`68,272 B → 2,712 B`, zero `bl __aarch64_read_tp`), non-volatile lifted RAM (`-DRECOMP_MEM_VOLATILE=`) + pure `const` `recomp_mem_base()`, `-fvisibility=hidden -fno-math-errno -fno-trapping-math -fomit-frame-pointer`, AArch64 NEON `XMM_*` + hardware `frintn/m/p/z` + `tools/opt_gen_nx.py` (4,129 functions localized, 3,725 frameless pure leaves), ultra-lean `RECOMP_ICALL` (`noinline cold` slow path, trace gated), lock-free `xbox_cs_shadow()`, 200 µs non-spinning `fence_spin_hook` (`MC3_FENCE_SLEEP=1`), and `MC3_PERF` `Core0 main frame` timer + `debug\mcdub3remix-nx-eur.elf`
- `build\r10-deko3d-30fps-locked\` — **199-module `mc3dub.dkpk` (346.2 KiB, unchanged from `r8`)** + **Profile-guided Core 0 native C/NEON overrides + Fixed `x27`/`x28` ABI + Cortex-A57 `.text.hot` packing + `kernel_bridge` fixes (`.text` 28.06 MB / −32.7% vs `r8`, NRO 33.32 MB / −29.7% vs `r8`)**: 10-insn `xbox_call_guest_asm` trampoline pinning `x27 = g_xbox_mem_offset` & `x28 = &g_recomp_cpu` (`15,885 → 0` `mrs tpidrro_el0`, `−70%` `adrp`), 53 `-O3 -ffp-contract=off` native C/NEON overrides in `recomp_fast_nx.c` (`~39%` of Core 0 self time, eliminating `sub_004163C0` `KickOff` spin/GIL yields + direct `xbox_nv2a_kick_put()`), `871` inlined `_ftol2`/`cvttss2si` call sites, `11,167` stripped `RECOMP_PREEMPT()` sites, `484` top racing & `timer`-DPC functions packed into `.text.hot` (`-O3`) with `18,731` cold functions in `.text.unlikely` (`-Os`), and `getenv`/`GetTickCount` 143k/s kernel-dispatch fixes (`main` racing kernel calls `10–16 → 1–2 ms/s`) + `debug\mcdub3remix-nx-eur.elf`
- `build\r11-deko3d-visual-fixes\` — **199-module `mc3dub.dkpk` (351.8 KiB, UPDATED — copy `shaders/mc3dub.dkpk` too!)** + **Three visual bug fixes on top of `r10`'s locked-30 FPS build**: (1) **Half-black building signs (`PARKING`, Hank's `HOTEL`) fixed** — removed `if (n_mips == 1u && !is_cube)` guard around `dk_fix_tile_size()` in `dk_tex.c` (and added for dynamic cubemaps in `nv2a_dk.c`), fixing `deko3d` 0.5.0's `rows = 8` (`h = 32` DXT) `TwoGobs`/`OneGob` tile-height mismatch on mipmapped signs (RenderDoc BC audit `4/4 → 0/4` half-black `64x32 BC1`); (2) **Blank Rockstar Games & Rockstar San Diego intro movies fixed** — restored `bytes_hash_full()` for linear (`is_lin`) CPU-written textures in `dk_tex.c` (matching `nv2a_gl.c`, `hf=0` in 3D racing), odd 8-byte stride in `bytes_hash()`, and single-pass `0x1E` linear upload fast path; (3) **Garage UI car-switching zoom fixed** — restored `3 × 12` (72-tap) grid across both outer bands in `fixed:fs_fill_steady` with strict `litL <= 1 && litR <= 1` check + `3 × 3` interior black-frame hold (0/297 false-zoomed frames vs 19/297 on `r10`) + `debug\mcdub3remix-nx-eur.elf`
- `build\r12-deko3d-pressback-fix\` — **199-module `mc3dub.dkpk` (351.8 KiB, unchanged from `r11`)** + **RenderDoc-verified `PRESS BACK` HUD stuck edge & thin black border fix (`ev=7756`)**: wrapped `hudIndicator::OnLayout` (`sub_000D0AF0`), `hudIndicator::Draw` (`sub_000D1010`), and `hudSprite::Draw` (`sub_000C4C90`/`sub_000C4A30`) in `recomp_fast_nx.c` (`MC3_HUD_INDICATOR_FIX=1`, set `0` to disable) to (1) shift CRT-overscan-anchored left-edge indicators flush at `x = -1` when active (`act_x 76 → 63`) and completely off-screen when inactive (`in_x -53 → -66`) and skip drawing when `!m_Showing` or `state <= 1`, eliminating the permanently stuck left edge, and (2) set `CLAMP_U | CLAMP_V` (`0x00010001u`) on non-tiled `[0..1]` `hudSprite` textures so `scale > 1.0` bilinear sampling never wraps opaque `col 0` onto transparent `col 127` (`dx = +13` darkening `-13 → 0.00`), plus `dk_conv_wrap(5) → DkWrapMode_ClampToEdge` in `dk_state.c` + `debug\mcdub3remix-nx-eur.elf`

## Known Open Items / Console Checks

- `r12-deko3d-pressback-fix` preserves `r10`'s locked-30 FPS real-Switch performance and all `r11` visual fixes while fixing both `PRESS BACK` issues: verified in Ryujinx (`r50_r12_tokyo_verify`, 115 frames: flush left edge open, `0.00` pixel darkening at `dx=+11..+19` open & sliding, `edge0_25=0` dismissed, crisp Rockstar intro, zero `progcache_missing.bin`).
- Test `r12-deko3d-pressback-fix` on real Switch hardware (copy `mcdub3remix-nx-eur.nro`; also copy `shaders/mc3dub.dkpk` if upgrading from `r10` or earlier).
- Extended playthrough (career progression, Atlanta/Detroit/Tokyo, rain, garage customization, additional races) to capture any remaining `ProgRec`s via `progcache_missing.bin` into `mc3dub.dkpk`.
- Remaining optional parity items: `hd_pack` background upload hook, `RECOMP_GL_UI_SCALE` pass invocation, `RECOMP_GL_DUMP` / F12 frame dumps, and removing `MC3_VULKAN` from Switch build options once Deko3D parity is signed off.
