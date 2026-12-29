cmake_minimum_required(VERSION 3.20)

# ============================================================================
# Midnight Club 3: DUB Edition (Xbox) - Static Recompilation
#
# Hosts: Linux (GCC, SDL2 + OpenGL or Vulkan; the day-to-day debug build) and
# Nintendo Switch homebrew (devkitA64 + libnx, built with switch/build.sh).
# Layout and workflow: README.md, CLAUDE.md, docs/decisions/.
# ============================================================================

project(mcdub3 C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX)

set(XBOXRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/xboxrecomp" CACHE PATH
    "xboxrecomp toolkit (vendored; see docs/decisions/0002)")

# Which game: dub (Midnight Club 3: DUB Edition) or remix (DUB Edition
# Remix). Each has its own config/<game>/ (XBE facts, editions, seeds,
# game.h), src/games/<game>/recomp_manual.c (the overrides, at its own
# addresses) and work-<game>/ (lift and builds); tools/env.sh sets
# MC3_GAME from GAME=. Everything else is shared.
if(DEFINED ENV{MC3_GAME})
    set(_mc3_game "$ENV{MC3_GAME}")
else()
    set(_mc3_game "dub")
endif()
set(MC3_GAME "${_mc3_game}" CACHE STRING "Game: dub or remix")
set(MC3_CONFIG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/config/${MC3_GAME}")
set(MC3_MANUAL_C "${CMAKE_CURRENT_SOURCE_DIR}/src/games/${MC3_GAME}/recomp_manual.c")
if(NOT EXISTS "${MC3_MANUAL_C}")
    message(FATAL_ERROR "No overrides for game '${MC3_GAME}' (${MC3_MANUAL_C}).")
endif()

# The lifted C (~100 MB) is generated from the retail XBE by tools/regen.sh
# and never committed. Default matches tools/env.sh: <repo>/work-<game>.
if(DEFINED ENV{MC3_WORK})
    set(_mc3_work "$ENV{MC3_WORK}")
else()
    set(_mc3_work "${CMAKE_CURRENT_SOURCE_DIR}/work-${MC3_GAME}")
endif()
set(MC3_GEN_DIR "${_mc3_work}/gen" CACHE PATH
    "tools.recomp output (recomp_*.c, recomp_funcs.h, recomp_types.h)")
if(NOT EXISTS "${MC3_GEN_DIR}/recomp_funcs.h")
    message(FATAL_ERROR "No generated code in ${MC3_GEN_DIR}. Run tools/first_lift.sh "
                        "(or tools/regen.sh), or pass -DMC3_GEN_DIR=<dir>.")
endif()
if(NOT EXISTS "${MC3_CONFIG_DIR}/xbe_facts.h")
    message(FATAL_ERROR "config/${MC3_GAME}/xbe_facts.h is missing: run make lift GAME=${MC3_GAME}.")
endif()

# On the Switch: sdmc:/switch/<MC3_SD_DIR>/ for the game, saves, settings and
# caches; files in it are named after MC3_APP (<MC3_APP>.nro, _env.txt, _log.txt).
# Per game: mcdub3 / mcdub3-nx for the DUB Edition, mcdub3remix /
# mc3remix-nx for the Remix (config/<game>/game.env says the same for
# the scripts). The executable is named after MC3_APP too.
if(MC3_GAME STREQUAL "remix")
    set(_app "mcdub3remix")
    set(_sd_dir "mc3remix-nx")
    set(MC3_GAME_TITLE "Midnight Club 3: DUB Edition Remix")
    set(MC3_DISC_PREFIX "game-remix")
else()
    set(_app "mcdub3")
    set(_sd_dir "mcdub3-nx")
    set(MC3_GAME_TITLE "Midnight Club 3: DUB Edition")
    set(MC3_DISC_PREFIX "game")
endif()
set(MC3_APP "${_app}" CACHE STRING "Application name: the NRO, the executable and their files")
set(MC3_SD_DIR "${_sd_dir}" CACHE STRING "Switch data directory, sdmc:/switch/<this>")
set(XBOXRECOMP_APP_NAME "${MC3_SD_DIR}" CACHE STRING "" FORCE)

# Native Deko3D renderer on Switch (default ON: no Mesa/EGL/GL/drm_nouveau).
# Set -DMC3_DEKO3D=OFF temporarily for OpenGL comparison builds.
if(NINTENDO_SWITCH)
    option(MC3_DEKO3D "Render with native Deko3D on Switch (no Mesa/EGL/GL)" ON)
else()
    set(MC3_DEKO3D OFF CACHE BOOL "Deko3D is Switch-only" FORCE)
endif()
set(XBOXRECOMP_DEKO3D ${MC3_DEKO3D} CACHE BOOL "" FORCE)

# Vulkan (nv2a_vk; NVK on the Switch) instead of OpenGL (nv2a_gl).
option(MC3_VULKAN "Render with Vulkan instead of OpenGL" OFF)
if(MC3_DEKO3D)
    set(MC3_VULKAN OFF CACHE BOOL "" FORCE)
endif()
set(XBOXRECOMP_VULKAN ${MC3_VULKAN} CACHE BOOL "" FORCE)

# Windows: the same renderer and SDL host as Linux and macOS, not the
# toolkit's Direct3D 11 path (MC3 draws through the pushbuffer executor).
if(WIN32)
    set(XBOXRECOMP_WIN_SDL_GL ON CACHE BOOL "" FORCE)
endif()

add_subdirectory(${XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/xboxrecomp)

file(GLOB MC3_GEN_SOURCES CONFIGURE_DEPENDS "${MC3_GEN_DIR}/*.c")

set(MC3_SOURCES
    src/main.c
    ${MC3_MANUAL_C}
    src/ac97_nabm.c
    src/difftest.c
    src/bink_native.c
)
if(NINTENDO_SWITCH)
    list(APPEND MC3_SOURCES src/switch_nx.c src/switch_saltynx.c)
    if(MC3_GAME STREQUAL "remix" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/games/remix/recomp_fast_nx.c")
        list(APPEND MC3_SOURCES src/games/remix/recomp_fast_nx.c)
    endif()
endif()
option(MC3_FUNC_PROF "Build with Core 0 function-level profiler (dev only)" OFF)
if(MC3_FUNC_PROF)
    list(APPEND MC3_SOURCES src/mc3_func_prof.c)
endif()
if(WIN32)
    list(APPEND MC3_SOURCES src/windows_host.c)   # settings, disc, log when double-clicked
endif()
if(ANDROID)
    list(APPEND MC3_SOURCES src/android_host.c)   # folder, settings, log (ADR 0010)
endif()

if(ANDROID)
    # SDL's Java activity loads the game as libmain.so and calls SDL_main.
    add_library(${PROJECT_NAME} SHARED ${MC3_SOURCES} ${MC3_GEN_SOURCES})
    set_target_properties(${PROJECT_NAME} PROPERTIES OUTPUT_NAME main)
    target_link_libraries(${PROJECT_NAME} PRIVATE log android)
else()
    add_executable(${PROJECT_NAME} ${MC3_SOURCES} ${MC3_GEN_SOURCES})
    set_target_properties(${PROJECT_NAME} PROPERTIES OUTPUT_NAME "${MC3_APP}")
endif()
target_link_libraries(${PROJECT_NAME} PRIVATE xboxrecomp)
target_compile_definitions(${PROJECT_NAME} PRIVATE MC3_APP="${MC3_APP}" MC3_SD_DIR="${MC3_SD_DIR}"
    MC3_GAME_TITLE="${MC3_GAME_TITLE}" MC3_DISC_PREFIX="${MC3_DISC_PREFIX}")
# Version (config/<game>/app.env) and build ID (CI: the run; locally "local"),
# printed at boot so a log names exactly what ran.
set(MC3_VERSION "1.0.0" CACHE STRING "Release version (config/<game>/app.env APP_VERSION)")
set(MC3_BUILD_ID "local" CACHE STRING "Build identifier (CI run, commit)")
set_property(SOURCE src/main.c APPEND PROPERTY COMPILE_DEFINITIONS
    MC3_VERSION="${MC3_VERSION}" MC3_BUILD_ID="${MC3_BUILD_ID}")
# The edition this package is for (empty or "universal": probes game/, game-eur/,
# game-usa/ and runs every edition in config/<game>/xbe_editions.h).
set(MC3_PACKAGE_EDITION "universal" CACHE STRING "Edition of this package (universal, eur, usa)")
if(MC3_PACKAGE_EDITION)
    set_property(SOURCE src/main.c src/android_host.c APPEND PROPERTY COMPILE_DEFINITIONS
        MC3_PACKAGE_EDITION="${MC3_PACKAGE_EDITION}")
endif()

# Windows: the icon (MC3_WIN_ICON, made by tools/windows/win_icon.py) and
# the version Explorer shows, as a resource in mcdub3.exe -- the desktop
# shortcut takes its icon from there. Skipped without a resource compiler.
if(WIN32)
    include(CheckLanguage)
    check_language(RC)
    if(CMAKE_RC_COMPILER)
        enable_language(RC)
        string(REGEX MATCHALL "[0-9]+" _v "${MC3_VERSION}.0.0.0.0")
        list(SUBLIST _v 0 4 _v)
        string(REPLACE ";" "," _vnum "${_v}")
        set(_rc "${CMAKE_BINARY_DIR}/${MC3_APP}.rc")
        set(_rc_text "")
        if(MC3_WIN_ICON AND EXISTS "${MC3_WIN_ICON}")
            string(APPEND _rc_text "1 ICON \"${MC3_WIN_ICON}\"\n")
        endif()
        string(APPEND _rc_text
"1 VERSIONINFO
FILEVERSION ${_vnum}
PRODUCTVERSION ${_vnum}
BEGIN
  BLOCK \"StringFileInfo\"
  BEGIN
    BLOCK \"040904B0\"
    BEGIN
      VALUE \"FileDescription\", \"Midnight Club 3: DUB Edition (${MC3_SD_DIR})\"
      VALUE \"ProductName\", \"${MC3_SD_DIR}\"
      VALUE \"ProductVersion\", \"${MC3_VERSION}\"
      VALUE \"FileVersion\", \"${MC3_VERSION}\"
      VALUE \"OriginalFilename\", \"${MC3_APP}.exe\"
    END
  END
  BLOCK \"VarFileInfo\"
  BEGIN
    VALUE \"Translation\", 0x409, 1200
  END
END
")
        file(WRITE "${_rc}" "${_rc_text}")
        target_sources(${PROJECT_NAME} PRIVATE "${_rc}")
    endif()
endif()
if(MC3_DEKO3D)
    target_compile_definitions(${PROJECT_NAME} PRIVATE MC3_DEKO3D=1)
elseif(MC3_VULKAN)
    target_compile_definitions(${PROJECT_NAME} PRIVATE MC3_VULKAN=1)
endif()

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${MC3_CONFIG_DIR}
    ${MC3_GEN_DIR}
    ${XBOXRECOMP_DIR}/include
)

# The generated chunks are huge straight-line functions. -O1 keeps GCC's time
# and memory per chunk sane on the PC; the Switch's CPU is the bottleneck, so
# it gets -O2, and so does Android (the same Tegra under switchroot; phones
# no faster). -fwrapv / no strict aliasing: x86 semantics, not C's.
if(NINTENDO_SWITCH OR ANDROID)
    set(MC3_GEN_OPT "-O2" CACHE STRING "Optimisation for the lifted code")
else()
    set(MC3_GEN_OPT "-O1" CACHE STRING "Optimisation for the lifted code")
endif()
set(MC3_GEN_FLAGS "${MC3_GEN_OPT};-w;-fno-strict-aliasing;-fwrapv")
if(NINTENDO_SWITCH)
    # Cortex-A57 Core 0 optimizations for lifted Xbox code:
    # - RECOMP_MEM_VOLATILE=: allow register caching/CSE/LICM/NEON loads on guest RAM
    #   (RECOMP_SPIN_HINT carries a compiler memory barrier; MMIO_RD/WR stays volatile).
    # - -fvisibility=hidden: eliminate GOT double-indirection under -fPIE.
    # - -fno-math-errno/-fno-trapping-math: single-insn hardware fsqrt/frint*.
    # - -fomit-frame-pointer: free x29 and drop mov x29, sp across 21k functions.
    # - -ffixed-x27/-ffixed-x28 + RECOMP_FIXED_REGS=1: pin g_xbox_mem_offset in
    #   x27 and &g_recomp_cpu in x28 across all lifted code via xbox_call_guest,
    #   eliminating >15k mrs tpidrro_el0 and >26k adrp/ldr reloads in hot code.
    list(APPEND MC3_GEN_FLAGS
        "-DRECOMP_MEM_VOLATILE="
        "-DRECOMP_FIXED_REGS=1"
        "-ffixed-x27"
        "-ffixed-x28"
        "-fvisibility=hidden"
        "-fno-math-errno"
        "-fno-trapping-math"
        "-fomit-frame-pointer"
    )
    # Manual override / pass-through TUs called from lifted code must preserve
    # x27/x28 without reading them (so host callers like main.c stay safe).
    set_property(SOURCE ${MC3_MANUAL_C} src/difftest.c src/bink_native.c
        APPEND PROPERTY COMPILE_OPTIONS "-ffixed-x27" "-ffixed-x28")
endif()
# Debug info for the lifted C is gigabytes per build tree. Off by default:
# backtraces and gdb breakpoints still name every sub_XXXXXXXX (symbols stay);
# turn it on to step through lifted C line by line.
option(MC3_GEN_DEBUGINFO "Debug info (-g) for the lifted code" OFF)
if(NOT MC3_GEN_DEBUGINFO)
    list(APPEND MC3_GEN_FLAGS "-g0")
endif()
if(MC3_FUNC_PROF)
    target_compile_definitions(${PROJECT_NAME} PRIVATE MC3_FUNC_PROF=1)
    list(APPEND MC3_GEN_FLAGS
        "-finstrument-functions"
        "-finstrument-functions-exclude-file-list=recomp_types.h,arm_neon.h,math.h,xbox_memory_layout.h"
    )
    set_property(SOURCE ${MC3_MANUAL_C} APPEND PROPERTY COMPILE_OPTIONS
        "-finstrument-functions"
        "-finstrument-functions-exclude-file-list=recomp_types.h,arm_neon.h,math.h,xbox_memory_layout.h"
    )
endif()
set_source_files_properties(${MC3_GEN_SOURCES} PROPERTIES COMPILE_OPTIONS "${MC3_GEN_FLAGS}")
if(NINTENDO_SWITCH AND MC3_GAME STREQUAL "remix" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/games/remix/recomp_fast_nx.c")
    set_source_files_properties(src/games/remix/recomp_fast_nx.c PROPERTIES COMPILE_OPTIONS
        "-O3;-fno-strict-aliasing;-fwrapv;-ffp-contract=off;-DRECOMP_MEM_VOLATILE=;-DRECOMP_FIXED_REGS=1;-ffixed-x27;-ffixed-x28;-fvisibility=hidden;-fno-math-errno;-fno-trapping-math;-fomit-frame-pointer;-g0")
endif()
target_link_libraries(${PROJECT_NAME} PRIVATE m)

# Movies: FFmpeg decodes Bink video in place of the lifted decoder
# (src/bink_native.c). Linux only for now; the Switch needs its own LGPL,
# Bink-only FFmpeg build. Without FFmpeg the lifted decoder plays the movies.
option(MC3_NATIVE_BINK "Decode Bink movies (video and sound) with FFmpeg" ON)
if(MC3_NATIVE_BINK)
    # Linux: the system's shared FFmpeg. Switch: devkitPro's static
    # switch-ffmpeg from the portlibs (in the pinned container image; GPL
    # build, all decoders, NEON) -- linked with its static dependency list.
    if(NINTENDO_SWITCH AND NOT PKG_CONFIG_EXECUTABLE
       AND EXISTS "$ENV{DEVKITPRO}/portlibs/switch/bin/aarch64-none-elf-pkg-config")
        set(PKG_CONFIG_EXECUTABLE "$ENV{DEVKITPRO}/portlibs/switch/bin/aarch64-none-elf-pkg-config")
    endif()
    find_package(PkgConfig)
    if(PkgConfig_FOUND)
        if(NINTENDO_SWITCH)
            pkg_check_modules(MC3_FFMPEG libavformat libavcodec libavutil)
        else()
            pkg_check_modules(MC3_FFMPEG IMPORTED_TARGET libavformat libavcodec libavutil)
        endif()
    endif()
    if(MC3_FFMPEG_FOUND)
        target_compile_definitions(${PROJECT_NAME} PRIVATE MC3_NATIVE_BINK=1)
        if(NINTENDO_SWITCH)
            target_include_directories(${PROJECT_NAME} PRIVATE ${MC3_FFMPEG_STATIC_INCLUDE_DIRS})
            target_link_libraries(${PROJECT_NAME} PRIVATE ${MC3_FFMPEG_STATIC_LDFLAGS})
        else()
            target_link_libraries(${PROJECT_NAME} PRIVATE PkgConfig::MC3_FFMPEG)
        endif()
        # Movie sound plays on the runtime's software mixer (apu/apu.h).
        set_property(SOURCE src/bink_native.c APPEND PROPERTY
            INCLUDE_DIRECTORIES ${XBOXRECOMP_DIR}/src)
        message(STATUS "Bink movies: FFmpeg ${MC3_FFMPEG_libavcodec_VERSION}")
    else()
        message(STATUS "Bink movies: FFmpeg not found, lifted decoder")
    endif()
endif()

# ── Nintendo Switch homebrew (devkitA64 + libnx) ────────────────
if(NINTENDO_SWITCH)
    set(MC3_SWITCH_TITLE "${MC3_GAME_TITLE}" CACHE STRING "Title in hbmenu")
    set(MC3_SWITCH_AUTHOR "Laure Ladastra, EN07Z" CACHE STRING "Author in hbmenu")
    set(MC3_SWITCH_VERSION "1.0.0" CACHE STRING "Version in hbmenu")   # switch/build.sh sets all four
    set(MC3_SWITCH_ICON "" CACHE FILEPATH
        "256x256 baseline JPEG icon (switch/build.sh: from config/<game>/app.env APP_ICON; libnx default when empty)")

    if(MC3_DEKO3D)
        target_link_libraries(${PROJECT_NAME} PRIVATE deko3d stdc++ nx m)
    elseif(MC3_VULKAN)
        target_link_libraries(${PROJECT_NAME} PRIVATE nx m)    # NVK comes with nv2a_vk
    else()
        # stdc++ after Mesa: its GLSL compiler is C++, and with FFmpeg's static
        # flags in the line, CMake put Mesa after SDL2's -lstdc++ (2026-10-16).
        target_link_libraries(${PROJECT_NAME} PRIVATE EGL glapi drm_nouveau stdc++ nx m)
    endif()

    set(MC3_NACP "${CMAKE_CURRENT_BINARY_DIR}/${MC3_APP}.nacp")
    nx_generate_nacp(OUTPUT "${MC3_NACP}"
        NAME "${MC3_SWITCH_TITLE}" AUTHOR "${MC3_SWITCH_AUTHOR}"
        VERSION "${MC3_SWITCH_VERSION}")
    if(EXISTS "${MC3_SWITCH_ICON}")
        nx_create_nro(${PROJECT_NAME} NACP "${MC3_NACP}" ICON "${MC3_SWITCH_ICON}")
    else()
        nx_create_nro(${PROJECT_NAME} NACP "${MC3_NACP}")
    endif()
endif()
