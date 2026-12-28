cmake_minimum_required(VERSION 3.20)
project(nv2a_dk C)

# Native Deko3D C API renderer for the NV2A pushbuffer executor on Switch.
# Links ONLY deko3d, libnx and libm -- NO Mesa, EGL, GL or drm_nouveau.
# Precompiled DKSH Maxwell shaders are loaded from mc3dub.dkpk (built offline
# by tools/dk_shaders.py with uam).

add_library(xbox_nv2a_dk STATIC
    nv2a_dk.c
    dk_shader.c
    dk_state.c
    dk_tex.c
    dk_surf.c
    ../nv2a_gl/gl_vsh.c
    ../nv2a_gl/gl_psh.c
    ../nv2a_gl/hd_pack.c
)
target_include_directories(xbox_nv2a_dk PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(xbox_nv2a_dk PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../nv2a_gl
    ${CMAKE_CURRENT_SOURCE_DIR}/../kernel
)
target_link_libraries(xbox_nv2a_dk PUBLIC platform)

if(NINTENDO_SWITCH)
    target_sources(xbox_nv2a_dk PRIVATE switch_egl_stubs.c)
    target_link_libraries(xbox_nv2a_dk PUBLIC deko3d nx m)
else()
    message(FATAL_ERROR "xbox_nv2a_dk targets Nintendo Switch (Deko3D) only.")
endif()

target_compile_options(xbox_nv2a_dk PRIVATE -Wall -Wextra -Wno-unused-parameter -O3)
