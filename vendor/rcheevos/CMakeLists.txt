# rcheevos - https://github.com/RetroAchievements/rcheevos
# - RetroAchievements integration library (MIT license).
# - The upstream repository has no CMake support, so the library is built here from its sources.
# - Pinned to tag v12.5.0 (the submodule must be checked out at that tag).
# - rc_libretro.c and rc_client_raintegration.c are left out on purpose: the first one is only
#   meant for libretro cores and the second one is for the Windows-only RAIntegration DLL.

set(RC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/rcheevos")

if (NOT EXISTS "${RC_ROOT}/include/rc_client.h")
    message(FATAL_ERROR
        "rcheevos sources not found at ${RC_ROOT}. Run:\n"
        "  git submodule update --init --recursive")
endif ()

add_library(rcheevos STATIC
    ${RC_ROOT}/src/rc_client.c
    ${RC_ROOT}/src/rc_client_external.c
    ${RC_ROOT}/src/rc_compat.c
    ${RC_ROOT}/src/rc_util.c
    ${RC_ROOT}/src/rc_version.c

    ${RC_ROOT}/src/rapi/rc_api_common.c
    ${RC_ROOT}/src/rapi/rc_api_editor.c
    ${RC_ROOT}/src/rapi/rc_api_info.c
    ${RC_ROOT}/src/rapi/rc_api_runtime.c
    ${RC_ROOT}/src/rapi/rc_api_user.c

    ${RC_ROOT}/src/rcheevos/alloc.c
    ${RC_ROOT}/src/rcheevos/condition.c
    ${RC_ROOT}/src/rcheevos/condset.c
    ${RC_ROOT}/src/rcheevos/consoleinfo.c
    ${RC_ROOT}/src/rcheevos/format.c
    ${RC_ROOT}/src/rcheevos/lboard.c
    ${RC_ROOT}/src/rcheevos/memref.c
    ${RC_ROOT}/src/rcheevos/operand.c
    ${RC_ROOT}/src/rcheevos/rc_validate.c
    ${RC_ROOT}/src/rcheevos/richpresence.c
    ${RC_ROOT}/src/rcheevos/runtime.c
    ${RC_ROOT}/src/rcheevos/runtime_progress.c
    ${RC_ROOT}/src/rcheevos/trigger.c
    ${RC_ROOT}/src/rcheevos/value.c

    ${RC_ROOT}/src/rhash/aes.c
    ${RC_ROOT}/src/rhash/cdreader.c
    ${RC_ROOT}/src/rhash/hash.c
    ${RC_ROOT}/src/rhash/hash_disc.c
    ${RC_ROOT}/src/rhash/hash_encrypted.c
    ${RC_ROOT}/src/rhash/hash_rom.c
    ${RC_ROOT}/src/rhash/hash_zip.c
    ${RC_ROOT}/src/rhash/md5.c
)
add_library(rcheevos::rcheevos ALIAS rcheevos)

target_include_directories(rcheevos
    PUBLIC
        "$<BUILD_INTERFACE:${RC_ROOT}/include>"
        "$<BUILD_INTERFACE:${RC_ROOT}/src>"
    PRIVATE
        "$<BUILD_INTERFACE:${RC_ROOT}/src/rapi>"
        "$<BUILD_INTERFACE:${RC_ROOT}/src/rcheevos>"
        "$<BUILD_INTERFACE:${RC_ROOT}/src/rhash>"
)
set_target_properties(rcheevos PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)

# Enables rc_client's game identification API (rc_client_begin_identify_and_load_game and friends)
target_compile_definitions(rcheevos PUBLIC RC_CLIENT_SUPPORTS_HASH)

find_package(Threads REQUIRED)
target_link_libraries(rcheevos PRIVATE Threads::Threads)

# The library is third-party code: don't flood the build with its warnings
if (MSVC)
    target_compile_options(rcheevos PRIVATE /w)
    target_compile_definitions(rcheevos PRIVATE _CRT_SECURE_NO_WARNINGS)
else ()
    target_compile_options(rcheevos PRIVATE -w)
endif ()
