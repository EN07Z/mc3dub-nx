# Windows (MSYS2 CLANG64 cmake) wrapper for devkitPro's Switch toolchain.
# Avoids dkp-initialize-path.cmake's POSIX-only guard without modifying C:\devkitPro.
cmake_minimum_required(VERSION 3.13)

if(NOT CMAKE_SYSTEM_NAME)
    set(CMAKE_SYSTEM_NAME NintendoSwitch)
endif()

if(NOT DEFINED ENV{DEVKITPRO} OR "$ENV{DEVKITPRO}" STREQUAL "/opt/devkitpro")
    set(DEVKITPRO "C:/devkitPro")
else()
    file(TO_CMAKE_PATH "$ENV{DEVKITPRO}" DEVKITPRO)
endif()

list(APPEND CMAKE_MODULE_PATH "${DEVKITPRO}/cmake")
include(dkp-toolchain-common)

set(CMAKE_USER_MAKE_RULES_OVERRIDE "${DEVKITPRO}/cmake/dkp-rule-overrides.cmake")
set(DKP_BIN2S_ALIGNMENT 8)
__dkp_toolchain(devkitA64 aarch64 aarch64-none-elf)

set(NX_ROOT "${DEVKITPRO}/libnx")
set(DKP_INSTALL_PREFIX_INIT "${DEVKITPRO}/portlibs/switch")

__dkp_platform_prefix(
    "${DEVKITPRO}/portlibs/switch"
    "${NX_ROOT}"
)

set(PKG_CONFIG_EXECUTABLE "${CMAKE_CURRENT_LIST_DIR}/dkp_pkg_config.cmd" CACHE FILEPATH "" FORCE)

find_program(NX_ELF2NRO_EXE NAMES elf2nro HINTS "${DEVKITPRO}/tools/bin")
find_program(NX_ELF2KIP_EXE NAMES elf2kip HINTS "${DEVKITPRO}/tools/bin")
find_program(NX_ELF2NSO_EXE NAMES elf2nso HINTS "${DEVKITPRO}/tools/bin")
find_program(NX_BUILD_PFS0_EXE NAMES build_pfs0 HINTS "${DEVKITPRO}/tools/bin")
find_program(NX_NACPTOOL_EXE NAMES nacptool HINTS "${DEVKITPRO}/tools/bin")
find_program(NX_NPDMTOOL_EXE NAMES npdmtool HINTS "${DEVKITPRO}/tools/bin")
find_program(NX_UAM_EXE NAMES uam HINTS "${DEVKITPRO}/tools/bin")
find_file(NX_DEFAULT_ICON NAMES default_icon.jpg HINTS "${NX_ROOT}" NO_CMAKE_FIND_ROOT_PATH)
