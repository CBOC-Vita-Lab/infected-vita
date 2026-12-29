# Infected for the PS Vita: the application (title INFC00001).
#   Normal use: vita/app/build.sh      (LiveArea assets -> configure -> build -> infected.vpk -> dist/)
#   Manual:     source vita/app/env.sh && cmake -S vita/app -B build/vita -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake
#
# What it links, in one line: the PortableKit runtime (pk_runtime, from PORTABLEKIT_DIR) + the GLES2 renderer on
# vitaGL + the Infected profile + the lean recompiled game (liblean_vita.a, one cache entry to swap) + FFmpeg
# decoders (libavcodec/libavutil) + the platform layer in vita/platform/vita + this directory's application code.
cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VITASDK})
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
endif()

project(infected_vita C CXX ASM)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

get_filename_component(PROJ_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(VITA_TREE "${PROJ_ROOT}/vita")

# ---------------------------------------------------------------------------------------------------- cache options
if(EXISTS "${PROJ_ROOT}/third_party/PortableKit")
  set(_pk_default "${PROJ_ROOT}/third_party/PortableKit")
else()
  set(_pk_default "${PROJ_ROOT}/../PortableKit")
endif()
set(PORTABLEKIT_DIR "${_pk_default}" CACHE PATH "PortableKit checkout with patches/portablekit applied (scripts/get-portablekit.sh makes one in third_party/PortableKit)")
if(DEFINED ENV{VITA_SYSROOT})
  set(_sysroot_default "$ENV{VITA_SYSROOT}")
else()
  set(_sysroot_default "${VITA_TREE}/sysroot")
endif()
set(VITA_SYSROOT "${_sysroot_default}" CACHE PATH "sysroot with vitaGL, FFmpeg, vitaShaRK, SceShaccCgExt, taiHEN stubs, math-neon (vita/scripts)")
set(VITAGL_VARIANT "release" CACHE STRING "vitaGL library variant: release|debug|fast|store")
set(FFMPEG_VARIANT "nopt" CACHE STRING "FFmpeg variant: nopt | pt")
option(INFECTED_AOT_ONLY "Build zero-game-code Vita-only AOT VPK (compiles MIPS on-device via kubridge; no liblean_vita.a)" OFF)
set(LEAN_LIB "" CACHE FILEPATH "the lean recompiled game library made from your own disc (recomp/build_lib.sh vita; build.sh --lean-lib FILE)")
if(INFECTED_AOT_ONLY)
  set(LEAN_LIB "")
elseif(NOT LEAN_LIB)
  message(FATAL_ERROR "LEAN_LIB is not set. The recompiled game library is made from your own copy of the game: see docs/BUILDING.md (build.sh --lean-lib FILE).")
endif()
set(VITA_ATTRIBUTE2 "12" CACHE STRING "param.sfo ATTRIBUTE2 (extended memory mode); 0 = retail memory")
set(VITA_TITLEID "INFC00001" CACHE STRING "title id")
set(VITA_APP_NAME "Infected" CACHE STRING "bubble name")
set(VITA_VERSION "02.20" CACHE STRING "version ##.##")
set(LIVEAREA_DIR "${CMAKE_BINARY_DIR}/livearea" CACHE PATH "generated LiveArea tree (contains sce_sys/)")
set(RETROFLOW_DIR "${CMAKE_BINARY_DIR}/retroflow" CACHE PATH "RetroFlow pictures (COVERS/Homebrew/<id>.png, BACKGROUNDS/Homebrew/<id>.png); the app copies them to ux0:data/RetroFlow/ on its first start when RetroFlow is installed")
set(NEWLIB_HEAP_MIB "144" CACHE STRING "_newlib_heap_size_user in MiB (includes 22 MiB rend_arena carved inside VGL_MEM_EXTERNAL; see src/app_memory.cpp)")
set(INFECTED_TEXT_PAD 0 CACHE STRING "bytes of padding in .text (build.sh sets it so vita-elf-create finds room after the code segment)")
# Default: the pack committed in vita/shaders (checked against the shader sources by vita/scripts/check_shader_pack.sh).
set(_default_shader_dir "")
if(EXISTS "${VITA_TREE}/shaders/shaders.vgxpack")
  set(_default_shader_dir "${VITA_TREE}/shaders")
endif()
set(INFECTED_SHADER_CACHE_DIR "${_default_shader_dir}" CACHE PATH "a folder with shaders.vgxpack (vita/shaders), or a vitaGL shader cache (the shader_cache folder of a run: v3/v/XX/*.gxp, v3/f/XX/*.gxp; a 1.0 cache with v2/ goes through vita/scripts/shader-cache-to-v3.sh first) to ship in the VPK; packed into shaders.vgxpack when INFECTED_PACK_SHADERS=ON")
option(INFECTED_PACK_SHADERS "Pack shipped shader cache into single-file VGXPACK1 (shaders.vgxpack) for <0.2s RAM warm-up" ON)
set(INFECTED_PGO "OFF" CACHE STRING "Profile-guided optimisation mode: OFF | GEN | USE")
set(INFECTED_PGO_DIR "" CACHE PATH "Merged .gcda directory when INFECTED_PGO=USE")
set(INFECTED_ORDER_LD "" CACHE FILEPATH "Optional GNU ld --section-ordering-file (order.ld) from vita/scripts/gen_order_ld.py")
option(INFECTED_SAMPLER_FORVM "Force-link weak SceKernel*ForVM imports for on-console 1 ms PC/LR sampling (requires CapUnlocker)" OFF)
set(INFECTED_NO_GL OFF CACHE BOOL "build without the GL renderer (headless logging renderer only)")

if(VITAGL_VARIANT STREQUAL "release")
  set(VGL_SUFFIX "")
elseif(VITAGL_VARIANT MATCHES "^(debug|fast|store|profile)$")
  set(VGL_SUFFIX "_${VITAGL_VARIANT}")
else()
  message(FATAL_ERROR "VITAGL_VARIANT must be release|debug|fast|store|profile")
endif()
set(FFMPEG_ROOT "${VITA_SYSROOT}/ffmpeg-${FFMPEG_VARIANT}/ffmpeg-vita")
set(_required_libs
  "${VITA_SYSROOT}/lib/libvitaGL${VGL_SUFFIX}.a"
  "${FFMPEG_ROOT}/lib/libavcodec.a"
  "${FFMPEG_ROOT}/lib/libavutil.a")
if(NOT INFECTED_AOT_ONLY)
  list(APPEND _required_libs "${LEAN_LIB}")
endif()
foreach(f ${_required_libs})
  if(NOT EXISTS "${f}")
    message(FATAL_ERROR "missing ${f}")
  endif()
endforeach()

# ---------------------------------------------------------------------------------------------------- compile flags
set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# -fshort-enums is the vitasdk default and the whole runtime is built with it; FFmpeg headers are only seen by the two decoder TUs
# (atrac_decoder.cpp, avc_decoder.cpp), which are compiled with -fno-short-enums (see below).
set(ARCH_FLAGS "-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fomit-frame-pointer -munaligned-access -ffunction-sections -fdata-sections -fno-semantic-interposition")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${ARCH_FLAGS} -O2 -g -fno-math-errno")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${ARCH_FLAGS} -O2 -g -fno-math-errno -fno-rtti")
set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -mfpu=neon -mfloat-abi=hard")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-q -Wl,-O2 -Wl,--no-enum-size-warning")
if(NOT INFECTED_PGO STREQUAL "GEN")
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--gc-sections")
endif()

# Extra preprocessor definitions for a measurement or test build (build.sh --define NAME[=VALUE]); the release has none.
set(INFECTED_EXTRA_DEFINES "" CACHE STRING "semicolon-separated definitions added to every target")
if(INFECTED_EXTRA_DEFINES)
  add_compile_definitions(${INFECTED_EXTRA_DEFINES})
  message(STATUS "extra definitions: ${INFECTED_EXTRA_DEFINES}")
endif()

# ---------------------------------------------------------------------------------------------------- PortableKit
set(PORTABLEKIT_BUILD_RUNTIME_LIBRARY ON CACHE BOOL "" FORCE)
set(PSPRECOMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PSPRECOMP_CCACHE OFF CACHE BOOL "" FORCE)
set(PSPRECOMP_BUILD_LOCK OFF CACHE BOOL "" FORCE)
if(INFECTED_AOT_ONLY)
  set(PORTABLEKIT_ARM_AOT ON CACHE BOOL "" FORCE)
  set(PORTABLEKIT_VITA_KUBRIDGE ON CACHE BOOL "" FORCE)
else()
  set(PORTABLEKIT_ARM_AOT OFF CACHE BOOL "" FORCE)
  set(PORTABLEKIT_VITA_KUBRIDGE OFF CACHE BOOL "" FORCE)
endif()
# newlib hides the POSIX 2008 names (strnlen, ...) under -std=c++20 unless _GNU_SOURCE is set; g++ on Linux defines it itself.
add_compile_definitions(_GNU_SOURCE)
add_subdirectory("${PORTABLEKIT_DIR}" portablekit_fw EXCLUDE_FROM_ALL)
set(PK "${PORTABLEKIT_DIR}")
if(INFECTED_AOT_ONLY)
  target_include_directories(psprecomp_core PRIVATE "${VITA_TREE}/scripts")
endif()

# pk_runtime holds hle_media.cpp / the decoders, which choose their backend by macro: the GLES2 renderer and FFmpeg.
set(PK_DEFS PORTABLEKIT_HAS_FFMPEG=1)
if(NOT INFECTED_NO_GL)
  list(APPEND PK_DEFS PORTABLEKIT_HAS_GL_RENDERER=1)
endif()
target_compile_definitions(pk_runtime PRIVATE ${PK_DEFS})
target_include_directories(pk_runtime PRIVATE "${FFMPEG_ROOT}/include" "${VITA_SYSROOT}/include")
# Source file properties are directory scoped: they must be attached to the directory pk_runtime lives in.
set_source_files_properties("${PK}/host/audio/atrac_decoder.cpp" "${PK}/host/movie/avc_decoder.cpp"
                            TARGET_DIRECTORY pk_runtime PROPERTIES COMPILE_OPTIONS "-fno-short-enums")
# Hot Core-0/Core-2 GE/vertex/texture/kernel/audio TUs benefit substantially from -O3 -funroll-loops auto-vectorization on Cortex-A9.
# Audited single-owner GPU/GE/audio TUs also disable threadsafe-statics (__cxa_guard_acquire + dmb overhead).
# Use APPEND so atrac_decoder.cpp keeps -fno-short-enums set above.
set(_pk_hot_general
  "${PK}/src/exec.cpp"
  "${PK}/src/runtime.cpp"
  "${PK}/host/kernel/kernel.cpp"
  "${PK}/host/hle/hle_media.cpp"
  "${PK}/host/hle/hle_threadman.cpp"
  "${PK}/host/hle/hle_atrac.cpp"
  "${PK}/host/gpu/ge_worker.cpp"
  "${PK}/host/gpu/texture_decode.cpp"
  "${PK}/host/audio/atrac_decoder.cpp")
set(_pk_hot_single_owner
  "${PK}/host/gpu/ge_state.cpp"
  "${PK}/host/gpu/ge_capture.cpp"
  "${PK}/host/gpu/split_renderer.cpp"
  "${PK}/host/audio/sas_core.cpp"
  "${PK}/host/audio/audio_sink.cpp")
set_property(SOURCE ${_pk_hot_general} TARGET_DIRECTORY pk_runtime APPEND PROPERTY COMPILE_OPTIONS "-O3;-funroll-loops;-fno-trapping-math;-fno-signed-zeros;-freciprocal-math")
set_property(SOURCE ${_pk_hot_single_owner} TARGET_DIRECTORY pk_runtime APPEND PROPERTY COMPILE_OPTIONS "-O3;-funroll-loops;-fno-threadsafe-statics;-fno-trapping-math;-fno-signed-zeros;-freciprocal-math")
set_property(SOURCE
  "${PK}/host/hle/hle_io.cpp"
  "${PK}/host/kernel/iso_read_cache.cpp"
  "${PK}/host/kernel/iso_image.cpp"
  TARGET_DIRECTORY pk_runtime APPEND PROPERTY COMPILE_OPTIONS "-O3")
set_property(SOURCE
  "${PK}/host/gpu/ge_worker.cpp"
  "${PK}/host/gpu/ge_state.cpp"
  "${PK}/host/gpu/texture_decode.cpp"
  "${PK}/host/gpu/split_renderer.cpp"
  "${PK}/host/audio/sas_core.cpp"
  "${PK}/host/audio/audio_sink.cpp"
  "${PK}/host/audio/atrac_decoder.cpp"
  "${PK}/host/hle/hle_threadman.cpp"
  "${PK}/host/hle/hle_atrac.cpp"
  "${PK}/host/hle/hle_io.cpp"
  "${PK}/host/kernel/iso_read_cache.cpp"
  TARGET_DIRECTORY pk_runtime APPEND PROPERTY COMPILE_OPTIONS "-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
set(_pk_pgo_sources ${_pk_hot_general} ${_pk_hot_single_owner})
if(INFECTED_PGO STREQUAL "GEN")
  set(_pk_pgo_flags "-fprofile-generate;-fno-profile-values;-fprofile-update=atomic;-fprofile-info-section=gcov_info")
  set_property(SOURCE ${_pk_pgo_sources} TARGET_DIRECTORY pk_runtime APPEND PROPERTY COMPILE_OPTIONS "${_pk_pgo_flags}")
elseif(INFECTED_PGO STREQUAL "USE")
  if(INFECTED_PGO_DIR)
    set(_pk_pgo_flags "-fprofile-use=${INFECTED_PGO_DIR};-fprofile-prefix-path=${CMAKE_BINARY_DIR};-fno-profile-values;-fprofile-partial-training;-fprofile-correction;-Wmissing-profile;-Wno-error=coverage-mismatch")
  else()
    set(_pk_pgo_flags "-fprofile-use;-fprofile-prefix-path=${CMAKE_BINARY_DIR};-fno-profile-values;-fprofile-partial-training;-fprofile-correction;-Wmissing-profile;-Wno-error=coverage-mismatch")
  endif()
  set_property(SOURCE ${_pk_pgo_sources} TARGET_DIRECTORY pk_runtime APPEND PROPERTY COMPILE_OPTIONS "${_pk_pgo_flags}")
endif()
# The GE dump reader needs uncompress(); the SDK has no zlib, so a small inflate (src/tiny_zlib.cpp) stands behind a zlib.h shim.
set_source_files_properties("${PK}/host/gpu/ge_dump.cpp" TARGET_DIRECTORY pk_runtime PROPERTIES
                            COMPILE_DEFINITIONS "PORTABLEKIT_HAS_ZLIB=1" INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/src/zlib_shim")
# psprecomp_core is a different target; its own warnings are not ours to fix.
target_compile_options(psprecomp_core PRIVATE -O3 -Wno-conversion -Wno-shadow -Wno-pedantic)

# ---------------------------------------------------------------------------------------------------- embedded NID table
set(NIDS_INC "${CMAKE_BINARY_DIR}/generated_nids/nid_table.inc")
set(NIDS_CSV "${PK}/configs/nids.csv")
if(EXISTS "${PROJ_ROOT}/port/config/nids.csv")
  list(APPEND NIDS_CSV "${PROJ_ROOT}/port/config/nids.csv")
endif()
string(REPLACE ";" "|" NIDS_INPUT "${NIDS_CSV}")
add_custom_command(OUTPUT "${NIDS_INC}"
  COMMAND "${CMAKE_COMMAND}" "-DINPUT=${NIDS_INPUT}" "-DOUTPUT=${NIDS_INC}" -P "${PK}/tools/embed_nids.cmake"
  DEPENDS ${NIDS_CSV} "${PK}/tools/embed_nids.cmake" COMMENT "Embedding the NID table"
  VERBATIM)

# ---------------------------------------------------------------------------------------------------- the application
set(APP_SOURCES
  src/app_main.cpp
  src/app_adhoc_vita.cpp
  src/app_boot_guard.cpp
  src/app_livearea_sync.cpp
  src/app_config.cpp
  src/app_log.cpp
  src/app_stdio_lock.cpp
  src/app_memory.cpp
  src/app_ui.cpp
  src/app_status.cpp
  src/app_prof.cpp
  src/app_pad_script.cpp
  src/app_fatal.cpp
  src/app_platform_hooks.cpp
  src/app_settings.cpp
  src/app_hd_movie.cpp
  src/app_movie_hwdec.cpp
  src/app_iso.cpp
  src/app_boot_art.cpp
  src/boot_art_core.cpp
  src/psp_livearea_autogen.cpp
  src/app_install.cpp
  src/app_bench.cpp
  src/sha256_stream.cpp
  src/tiny_zlib.cpp
  src/app_glue.cpp
  src/vita_fasttls.c
  src/vita_rend_arena.cpp
  src/vita_neon_memops.cpp
  src/vita_aeabi_memops.S
  src/fast_gettimeofday_vita.cpp
  src/vita_shader_sentinel.cpp
  src/vita_runtime_fixes.cpp
  src/vita_diag_tstat.cpp
  src/vita_pgo_rt.cpp
  src/vita_exit_trace.cpp
  src/text_pad.cpp)
if(INFECTED_AOT_ONLY)
  list(APPEND APP_SOURCES src/kubridge_guard.cpp)
  set_source_files_properties(
    src/kubridge_guard.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
endif()
set_source_files_properties(
  src/vita_aeabi_memops.S
  PROPERTIES COMPILE_OPTIONS "-mthumb;-mcpu=cortex-a9")
set_source_files_properties(
  src/vita_fasttls.c
  PROPERTIES COMPILE_OPTIONS "-O3;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
set_source_files_properties(
  src/vita_rend_arena.cpp
  src/vita_runtime_fixes.cpp
  src/vita_diag_tstat.cpp
  src/vita_pgo_rt.cpp
  src/vita_exit_trace.cpp
  PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
set_source_files_properties(
  src/vita_neon_memops.cpp
  PROPERTIES COMPILE_OPTIONS "-O3;-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
set_source_files_properties(
  src/fast_gettimeofday_vita.cpp
  PROPERTIES COMPILE_OPTIONS "-O3")

# The PortableKit loading screen (host/loading): the bar, the plate from the disc's art, the one-way state machine.
list(APPEND APP_SOURCES "${PK}/host/loading/loading_screen.cpp" "${PK}/host/loading/loading_art.cpp")
set_source_files_properties(src/psp_livearea_autogen.cpp src/app_iso.cpp PROPERTIES COMPILE_DEFINITIONS "PSP_LIVEAREA_WITH_ISO=1")
set_property(SOURCE ${APP_SOURCES} APPEND PROPERTY COMPILE_OPTIONS "-fno-unwind-tables;-fno-asynchronous-unwind-tables")

set(_app_pgo_opts)
if(INFECTED_PGO STREQUAL "GEN")
  set(_app_pgo_opts "-fprofile-generate;-fno-profile-values;-fprofile-update=atomic;-fprofile-info-section=gcov_info")
elseif(INFECTED_PGO STREQUAL "USE")
  if(INFECTED_PGO_DIR)
    set(_app_pgo_opts "-fprofile-use=${INFECTED_PGO_DIR};-fprofile-prefix-path=${CMAKE_BINARY_DIR};-fno-profile-values;-fprofile-partial-training;-fprofile-correction;-Wmissing-profile;-Wno-error=coverage-mismatch")
  else()
    set(_app_pgo_opts "-fprofile-use;-fprofile-prefix-path=${CMAKE_BINARY_DIR};-fno-profile-values;-fprofile-partial-training;-fprofile-correction;-Wmissing-profile;-Wno-error=coverage-mismatch")
  endif()
endif()
set_property(SOURCE src/vita_rend_arena.cpp APPEND PROPERTY COMPILE_OPTIONS "-O3;-funroll-loops;-fno-threadsafe-statics")
if(_app_pgo_opts)
  set_property(SOURCE src/vita_rend_arena.cpp src/vita_neon_memops.cpp src/vita_fasttls.c APPEND PROPERTY COMPILE_OPTIONS "${_app_pgo_opts}")
endif()

set(GL_SOURCES)
if(NOT INFECTED_NO_GL)
  # The framework's list of the renderer (gl_renderer, shaders, overlay panel, mip chains, PNG, HD textures), minus its EGL platform file.
  set(_pk_gl ${PORTABLEKIT_GL_RENDERER_SOURCES})
  if(NOT _pk_gl)
    message(FATAL_ERROR "PORTABLEKIT_GL_RENDERER_SOURCES is empty: ${PK} is not a PortableKit with the GL renderer")
  endif()
  list(FILTER _pk_gl EXCLUDE REGEX "gl_platform_egl")
  foreach(f ${_pk_gl})
    list(APPEND GL_SOURCES "${PK}/${f}")
  endforeach()
  list(APPEND GL_SOURCES
    "${PK}/host/gpu/renderer.cpp"
    src/gl_platform_vita.cpp)
  set(_gl_hot_opts "-O3;-funroll-loops;-fno-threadsafe-statics")
  if(_app_pgo_opts)
    list(APPEND _gl_hot_opts ${_app_pgo_opts})
  endif()
  set_source_files_properties(
    "${PK}/host/gpu/gl/gl_renderer.cpp"
    "${PK}/host/gpu/gl/gl_shaders.cpp"
    "${PK}/host/gpu/gl/gl_hd_textures.cpp"
    "${PK}/host/gpu/mip_chain.cpp"
    "${PK}/host/gpu/mmpx.cpp"
    "${PK}/host/gpu/renderer.cpp"
    src/gl_platform_vita.cpp
    PROPERTIES COMPILE_OPTIONS "${_gl_hot_opts}")
  set_source_files_properties("${PK}/host/gpu/hd_upscale.cpp" TARGET_DIRECTORY pk_runtime PROPERTIES COMPILE_OPTIONS "${_gl_hot_opts};-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
  set_property(SOURCE ${GL_SOURCES} APPEND PROPERTY COMPILE_OPTIONS "-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables;-fno-trapping-math;-fno-signed-zeros;-freciprocal-math")
endif()

# renderer.cpp's default_window_title() reads this generated header (portablekit_add_game makes it for the desktop port)
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated_version/portablekit_build_label.hpp" CONTENT
"#pragma once
namespace portablekit { inline constexpr const char *kBuildLabel = \"vita\"; }
")

set_source_files_properties(src/text_pad.cpp PROPERTIES COMPILE_DEFINITIONS "INFECTED_TEXT_PAD=${INFECTED_TEXT_PAD}")   # only this file rebuilds when the pad changes

add_executable(infected
  ${APP_SOURCES}
  ${GL_SOURCES}
  "${PROJ_ROOT}/port/host/infected_profile.cpp"
  "${PROJ_ROOT}/port/host/infected_tuning.cpp"      # enemy density and view distance (GameProfile::frame_hook); the profile refers to it
  "${PROJ_ROOT}/port/host/infected_bot.cpp"         # the play-through bot (config.txt `bot=1`, bench=play); the tuning module installs and ticks it
  "${PROJ_ROOT}/port/host/infected_controls.cpp"    # true twin-stick camera/movement hooks for Modern layout
  "${PK}/host/generated_stub.cpp"
  "${PK}/host/crypto_keys_builtin.cpp"
  "${NIDS_INC}")
set_source_files_properties(
  "${PROJ_ROOT}/port/host/infected_profile.cpp"
  "${PROJ_ROOT}/port/host/infected_bot.cpp"
  PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
set_source_files_properties(
  "${PROJ_ROOT}/port/host/infected_tuning.cpp"
  "${PROJ_ROOT}/port/host/infected_controls.cpp"
  PROPERTIES COMPILE_OPTIONS "-O3;-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
if(INFECTED_AOT_ONLY)
  # NEON replacements of the game's hottest loops. The order of additions and the handling of NaN are the game's: no fast-math.
  target_sources(infected PRIVATE "${PROJ_ROOT}/port/host/infected_native.cpp")
  set_source_files_properties("${PROJ_ROOT}/port/host/infected_native.cpp" PROPERTIES COMPILE_OPTIONS "-O3;-ffp-contract=off;-fno-exceptions;-fno-unwind-tables;-fno-asynchronous-unwind-tables")
endif()
target_compile_options(infected PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(infected PRIVATE ${PK_DEFS}
  NEWLIB_HEAP_MIB=${NEWLIB_HEAP_MIB} INFECTED_VITA_TITLEID="${VITA_TITLEID}"
  # Our vitaGL has patch 0003 (scripts/patches): the GL renderer's vgl_skip_redundant setting can switch it on.
  PORTABLEKIT_VITAGL_SKIP_REDUNDANT=1
  # and patch 0004: the HD textures' compressed mip chains are reserved at level 0 (no wait for the GPU between levels).
  PORTABLEKIT_VITAGL_RESERVE_MIPS=1
  PORTABLEKIT_VITAGL_ALLOC_MIPS=1
  # and patches 0005 (bounded wait for the garbage collector, counters) and 0006/0007 (scene begin checked, scene counters and options).
  PORTABLEKIT_VITAGL_STATS=1 PORTABLEKIT_VITAGL_SCENE=1)
if(VITAGL_VARIANT STREQUAL "debug")
  target_compile_definitions(infected PRIVATE INFECTED_VGL_DEBUG=1)
endif()
if(INFECTED_AOT_ONLY)
  target_compile_definitions(infected PRIVATE INFECTED_AOT_ONLY=1)
endif()
target_include_directories(infected PRIVATE
  "${PK}/host" "${PK}/third_party" "${PK}/include" "${PROJ_ROOT}/port/host"
  "${VITA_TREE}/platform" "${VITA_SYSROOT}/include"
  "${CMAKE_BINARY_DIR}/generated_nids" "${CMAKE_BINARY_DIR}/generated_version" src)
if(INFECTED_AOT_ONLY)
  target_include_directories(infected PRIVATE "${VITA_TREE}/scripts")
endif()

# the Vita platform layer (vitaGL, pad, audio pump, clocks, memory, files, log)
add_library(infected_platform_vita STATIC
  "${VITA_TREE}/platform/vita/platform_vita.cpp"
  "${VITA_TREE}/platform/vita/audio_vita.cpp"
  "${VITA_TREE}/platform/vita/gl_vita.cpp")
target_include_directories(infected_platform_vita PUBLIC "${VITA_TREE}/platform" "${VITA_SYSROOT}/include")
target_compile_options(infected_platform_vita PRIVATE -Wall -fno-exceptions -fno-rtti -fno-unwind-tables -fno-asynchronous-unwind-tables -Wno-unused-parameter -fno-trapping-math -fno-signed-zeros -freciprocal-math)
set_property(SOURCE "${VITA_TREE}/platform/vita/platform_vita.cpp" APPEND PROPERTY COMPILE_OPTIONS "-O3;-funroll-loops")
set_property(SOURCE "${VITA_TREE}/platform/vita/audio_vita.cpp" "${VITA_TREE}/platform/vita/gl_vita.cpp" APPEND PROPERTY COMPILE_OPTIONS "-O3;-funroll-loops;-fno-threadsafe-statics")
if(_app_pgo_opts)
  set_property(SOURCE "${VITA_TREE}/platform/vita/platform_vita.cpp" "${VITA_TREE}/platform/vita/audio_vita.cpp" "${VITA_TREE}/platform/vita/gl_vita.cpp" APPEND PROPERTY COMPILE_OPTIONS "${_app_pgo_opts}")
endif()

target_link_directories(infected PRIVATE "${VITA_SYSROOT}/lib" "${FFMPEG_ROOT}/lib")
set(FFMPEG_EXTRA_LIBS "")
if(FFMPEG_VARIANT STREQUAL "pt")
  set(FFMPEG_EXTRA_LIBS pthread)
endif()
# The lean library: g_lean_entry is only a WEAK reference of the runtime (exec.cpp), which does not pull an archive member by itself,
# so the table is forced in with -u, and --whole-archive is not needed (every thunk is reached through the table).
# Preserve VitaSDK startup symbols under -Wl,--gc-sections.
if(NOT INFECTED_AOT_ONLY)
  target_link_options(infected PRIVATE "LINKER:-u,g_lean_entry" "LINKER:-u,g_lean_entry_count")
endif()
target_link_options(infected PRIVATE
  "LINKER:-u,_newlib_heap_size_user"
  "LINKER:-u,sceUserMainThreadName"
  "LINKER:-u,sceUserMainThreadPriority"
  "LINKER:-u,sceUserMainThreadStackSize"
  "LINKER:-u,sceUserMainThreadCpuAffinityMask")
if(INFECTED_TEXT_PAD GREATER 0)
  target_link_options(infected PRIVATE "LINKER:-u,infected_text_pad")
endif()
if(INFECTED_SAMPLER_FORVM)
  target_link_options(infected PRIVATE
    "LINKER:-u,sceKernelSuspendThreadForVM"
    "LINKER:-u,sceKernelResumeThreadForVM"
    "LINKER:-u,sceKernelGetThreadContextForVM")
endif()
if(INFECTED_ORDER_LD AND EXISTS "${INFECTED_ORDER_LD}")
  target_link_options(infected PRIVATE "LINKER:--section-ordering-file,${INFECTED_ORDER_LD}")
endif()
if(INFECTED_PGO STREQUAL "GEN")
  target_compile_definitions(infected PRIVATE INFECTED_PGO_GEN=1 INFECTED_PGO_BUILD_DIR="${CMAKE_BINARY_DIR}")
endif()
# INFECTED_LEAN_LTO: LEAN_LIB is the link-time-optimisation archive (build_lib.sh with LEAN_LTO=1). The link then compiles the
# game's code as one program, with the lean flags (no fused multiply-add: the guest has none) and two jobs. Only the lean
# objects carry GIMPLE; the rest of the application is linked as before.
option(INFECTED_LEAN_LTO "LEAN_LIB holds LTO objects" OFF)
set(INFECTED_LTO_JOBS "2" CACHE STRING "Parallel LTO link jobs (-flto=<val>; kit_tool.py rewrites this to {jobs})")
if(INFECTED_LEAN_LTO AND NOT INFECTED_AOT_ONLY)
  # -frandom-seed: without a fixed seed GCC seeds the LTO partitions from the clock/temporary names, and two links of the same
  # objects differ in a few hundred bytes of code (builder/kit proves the kit's link is byte-identical to this one).
  target_link_options(infected PRIVATE -flto=${INFECTED_LTO_JOBS} -flto-partition=balanced -frandom-seed=infected -O3 -fno-math-errno -ffp-contract=off
                      -fno-semantic-interposition -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fomit-frame-pointer -munaligned-access)
  if(INFECTED_PGO STREQUAL "GEN")
    target_link_options(infected PRIVATE -fprofile-generate -fno-profile-values -fprofile-update=atomic -fprofile-info-section=gcov_info)
  elseif(INFECTED_PGO STREQUAL "USE")
    if(INFECTED_PGO_DIR)
      target_link_options(infected PRIVATE "-fprofile-use=${INFECTED_PGO_DIR}" "-fprofile-prefix-path=${CMAKE_BINARY_DIR}" -fno-profile-values -fprofile-partial-training -fprofile-correction -Wno-missing-profile -Wno-error=coverage-mismatch)
    else()
      target_link_options(infected PRIVATE -fprofile-use "-fprofile-prefix-path=${CMAKE_BINARY_DIR}" -fno-profile-values -fprofile-partial-training -fprofile-correction -Wno-missing-profile -Wno-error=coverage-mismatch)
    endif()
  endif()
endif()
# libgcc and libstdc++ decide whether the program has threads by a WEAK reference to pthread_cancel (gthr-posix.h,
# __gthread_active_p). Nothing references it strongly, so in a static link it stayed 0 and the C++ runtime ran
# single-threaded: std::mutex locked nothing, shared_ptr counts were not atomic, and thread_local (emulated TLS) was one
# variable for every thread, which made the split renderer run every GL call on its walker. -u pulls it in.
# The other pthread functions the C++ runtime calls are weak references too, and a call to an undefined weak function
# links as a call to nothing: with pthread_once left out, the first guarded static (__cxa_guard_acquire) dereferenced a
# mutex that was never made. Every one of them is pulled in, and the build fails if one is still weak and undefined.
target_link_options(infected PRIVATE "LINKER:-u,pthread_cancel" "LINKER:-u,pthread_once" "LINKER:-u,pthread_cond_wait"
  "LINKER:-u,pthread_cond_broadcast" "LINKER:-u,pthread_cond_signal" "LINKER:-u,pthread_cond_timedwait"
  "LINKER:-u,pthread_getspecific" "LINKER:-u,pthread_setspecific" "LINKER:-u,pthread_key_create"
  "LINKER:-u,pthread_key_delete" "LINKER:-u,pthread_mutex_init" "LINKER:-u,pthread_mutex_destroy"
  "LINKER:-u,pthread_mutex_lock" "LINKER:-u,pthread_mutex_trylock" "LINKER:-u,pthread_mutex_unlock"
  "LINKER:-u,pthread_cond_init" "LINKER:-u,pthread_cond_destroy" "LINKER:-u,pthread_create" "LINKER:-u,pthread_join"
  "LINKER:-u,pthread_detach" "LINKER:-u,pthread_equal" "LINKER:-u,pthread_self" "LINKER:-u,sched_yield"
  "LINKER:-u,pthread_mutexattr_init" "LINKER:-u,pthread_mutexattr_settype" "LINKER:-u,pthread_mutexattr_destroy"
  "LINKER:-u,pthread_rwlock_rdlock" "LINKER:-u,pthread_rwlock_wrlock" "LINKER:-u,pthread_rwlock_unlock")
# One lock around the stdio calls that write and the ones that open and close files (src/app_stdio_lock.cpp), plus
# Wave 1 fast-TLS (vita_fasttls.c), 2-owner Core 2/Core 1 slab arena (vita_rend_arena.cpp), Cortex-A9 NEON memops
# (vita_neon_memops.cpp), and VitaSDK runtime fixes (vita_runtime_fixes.cpp).
target_link_options(infected PRIVATE
  "LINKER:--wrap,printf" "LINKER:--wrap,vprintf" "LINKER:--wrap,puts" "LINKER:--wrap,putchar" "LINKER:--wrap,fprintf"
  "LINKER:--wrap,vfprintf" "LINKER:--wrap,fputs" "LINKER:--wrap,fputc" "LINKER:--wrap,putc" "LINKER:--wrap,fwrite"
  "LINKER:--wrap,fflush" "LINKER:--wrap,fopen" "LINKER:--wrap,freopen" "LINKER:--wrap,fdopen" "LINKER:--wrap,tmpfile" "LINKER:--wrap,fclose"
  "LINKER:--wrap,__getreent" "LINKER:--wrap,pte_osTlsGetValue" "LINKER:--wrap,__emutls_get_address"
  "LINKER:--wrap,malloc" "LINKER:--wrap,free" "LINKER:--wrap,_free_r" "LINKER:--wrap,realloc" "LINKER:--wrap,_realloc_r" "LINKER:--wrap,calloc" "LINKER:--wrap,malloc_usable_size" "LINKER:--wrap,setvbuf"
  "LINKER:--wrap,memcpy" "LINKER:--wrap,memmove" "LINKER:--wrap,memset"
  "LINKER:--wrap,__aeabi_memcpy" "LINKER:--wrap,__aeabi_memcpy4" "LINKER:--wrap,__aeabi_memcpy8"
  "LINKER:--wrap,__aeabi_memmove" "LINKER:--wrap,__aeabi_memmove4" "LINKER:--wrap,__aeabi_memmove8"
  "LINKER:--wrap,__aeabi_memset" "LINKER:--wrap,__aeabi_memset4" "LINKER:--wrap,__aeabi_memset8"
  "LINKER:--wrap,__aeabi_memclr" "LINKER:--wrap,__aeabi_memclr4" "LINKER:--wrap,__aeabi_memclr8"
  "LINKER:--wrap,pte_osSemaphoreCancellablePend"
  "LINKER:--wrap,__sfp" "LINKER:--wrap,__sfp_lock_acquire" "LINKER:--wrap,__sfp_lock_release"
  "LINKER:--wrap,remove" "LINKER:--wrap,_lseek_r" "LINKER:--wrap,pthread_create" "LINKER:--wrap,shark_compile_shader_extended"
  "LINKER:--wrap,sceKernelAllocMemBlock" "LINKER:--wrap,sceKernelFreeMemBlock"
  "LINKER:--wrap,sceKernelExitProcess" "LINKER:--wrap,abort" "LINKER:--wrap,__assert_func" "LINKER:--wrap,exit")
add_custom_command(TARGET infected POST_BUILD
  COMMAND sh -c "if \"$1\" \"$2\" | grep -E '^ +w (pthread_|sched_)'; then echo 'error: pthread functions above are weak and undefined: add them to the -u list (vita/app/CMakeLists.txt)'; exit 1; fi" sh "${CMAKE_NM}" "$<TARGET_FILE:infected>"
  VERBATIM)
set(_lean_link_libs "${LEAN_LIB}" pk_runtime)
set(_kubridge_link_libs "")
if(INFECTED_AOT_ONLY)
  set(_lean_link_libs "")
  set(KUBRIDGE_STUBS_DIR "${CMAKE_CURRENT_BINARY_DIR}/kubridge_stubs")
  set(KUBRIDGE_IMPORTS_YML "${KUBRIDGE_STUBS_DIR}/kubridge_imports.yml")
  set(KUBRIDGE_STUB_LIB "${KUBRIDGE_STUBS_DIR}/libkubridge_stub.a")
  set(KUBRIDGE_GEN_SCRIPT "${KUBRIDGE_STUBS_DIR}/gen_kubridge_stub.py")
  file(MAKE_DIRECTORY "${KUBRIDGE_STUBS_DIR}")
  file(WRITE "${KUBRIDGE_GEN_SCRIPT}" [=[
import glob, hashlib, os, re, struct, subprocess, sys

exports_yml, imports_yml, stubs_dir, stub_lib, vitasdk, ar_bin, ranlib_bin = sys.argv[1:8]
txt = open(exports_yml, encoding="utf-8").read()
nid = struct.unpack(">I", hashlib.sha256(b"kubridge").digest()[:4])[0]
funcs = re.findall(r"-\s+(\w+)\s*:\s*(0x[0-9a-fA-F]+)", txt)
if not funcs:
    raise SystemExit(f"no functions parsed from {exports_yml}")

with open(imports_yml, "w", encoding="utf-8") as f:
    f.write(
        "modules:\n"
        "  kubridge:\n"
        "    nid: 0x28b303e2\n"
        "    libraries:\n"
        "      kubridge:\n"
        f"        nid: 0x{nid:08x}\n"
        "        kernel: false\n"
        "        version: 0x1\n"
        "        functions:\n"
    )
    for name, fnid in funcs:
        f.write(f"          {name}: {fnid}\n")

for old in glob.glob(os.path.join(stubs_dir, "*.S")) + glob.glob(os.path.join(stubs_dir, "*.o")):
    os.remove(old)
if os.path.exists(stub_lib):
    os.remove(stub_lib)

libs_gen = os.path.join(vitasdk, "bin", "vita-libs-gen-2")
subprocess.check_call([libs_gen, f"-yml={imports_yml}", f"-output={stubs_dir}"])

as_bin = os.path.join(vitasdk, "bin", "arm-vita-eabi-as")
objs = []
for s_file in sorted(glob.glob(os.path.join(stubs_dir, "*.S"))):
    o_file = s_file[:-2] + ".o"
    subprocess.check_call([as_bin, "--defsym", "GEN_WEAK_EXPORTS=0", s_file, "-o", o_file])
    objs.append(o_file)
if not objs:
    raise SystemExit(f"vita-libs-gen-2 produced no .S stubs in {stubs_dir}")

subprocess.check_call([ar_bin, "cru", stub_lib, *objs])
subprocess.check_call([ranlib_bin, stub_lib])
]=])
  add_custom_command(OUTPUT "${KUBRIDGE_STUB_LIB}"
    COMMAND python3 "${KUBRIDGE_GEN_SCRIPT}"
      "${VITA_TREE}/scripts/kubridge_exports.yml"
      "${KUBRIDGE_IMPORTS_YML}"
      "${KUBRIDGE_STUBS_DIR}"
      "${KUBRIDGE_STUB_LIB}"
      "${VITASDK}"
      "${CMAKE_AR}"
      "${CMAKE_RANLIB}"
    DEPENDS "${VITA_TREE}/scripts/kubridge_exports.yml" "${KUBRIDGE_GEN_SCRIPT}"
    COMMENT "Generating kubridge stub library (libkubridge_stub.a)"
    VERBATIM)
  add_custom_target(kubridge_stub_gen DEPENDS "${KUBRIDGE_STUB_LIB}")
  add_dependencies(infected kubridge_stub_gen)
  set(_kubridge_link_libs "${KUBRIDGE_STUB_LIB}")
  target_link_options(infected PRIVATE
    "LINKER:--wrap,kuKernelFlushCaches"
    "LINKER:--wrap,kuKernelRegisterExceptionHandler"
    "LINKER:--wrap,kuKernelReleaseExceptionHandler"
    "LINKER:--wrap,kuPowerGetSysClockFrequency"
    "LINKER:--wrap,kuKernelAllocMemBlock"
    "LINKER:--wrap,kuKernelCpuUnrestrictedMemcpy"
    "LINKER:--wrap,kuKernelMemProtect")
endif()

target_link_libraries(infected PRIVATE
  pk_runtime
  infected_platform_vita
  ${_lean_link_libs}
  psprecomp_core
  vitaGL${VGL_SUFFIX}
  vitashark
  SceShaccCgExt
  taihen_stub
  ${_kubridge_link_libs}
  mathneon
  avcodec
  avutil
  ${FFMPEG_EXTRA_LIBS}
  pthread
  SceGxm_stub
  SceShaccCg_stub
  SceDisplay_stub
  SceCtrl_stub
  SceTouch_stub
  SceAudio_stub
  ScePower_stub
  SceSysmodule_stub
  SceVideodec_stub
  SceSysmem_stub
  SceCommonDialog_stub
  SceNet_stub
  SceNetCtl_stub
  ScePspnetAdhoc_stub
  SceNetAdhocMatching_stub
  SceAppMgr_stub
  SceAppUtil_stub
  SceKernelModulemgr_stub
  SceKernelDmacMgr_stub
  SceIofilemgr_stub
  SceRtc_stub
  SceProcessmgr_stub
  m)
if(INFECTED_PGO STREQUAL "GEN")
  target_link_libraries(infected PRIVATE gcov)
endif()

# ---------------------------------------------------------------------------------------------------- package
set(sfo_flags "-d PARENTAL_LEVEL=1 -d ATTRIBUTE2=${VITA_ATTRIBUTE2}")
set(VITA_MKSFOEX_FLAGS "${sfo_flags}" CACHE STRING "vita-mksfoex flags" FORCE)
set(SHADER_CACHE_FILES "")
set(_shader_pack_target "")
if(INFECTED_SHADER_CACHE_DIR AND EXISTS "${INFECTED_SHADER_CACHE_DIR}/shaders.vgxpack")
  list(APPEND SHADER_CACHE_FILES FILE "${INFECTED_SHADER_CACHE_DIR}/shaders.vgxpack" "shader_cache/shaders.vgxpack")
  message(STATUS "shader cache: ${INFECTED_SHADER_CACHE_DIR}/shaders.vgxpack goes into the VPK as shader_cache/shaders.vgxpack")
elseif(INFECTED_SHADER_CACHE_DIR AND IS_DIRECTORY "${INFECTED_SHADER_CACHE_DIR}")
  file(GLOB_RECURSE _gxp CONFIGURE_DEPENDS RELATIVE "${INFECTED_SHADER_CACHE_DIR}" "${INFECTED_SHADER_CACHE_DIR}/*.gxp")
  list(LENGTH _gxp _gxp_count)
  if(INFECTED_PACK_SHADERS AND _gxp_count GREATER 0)
    set(_gxp_deps "")
    foreach(f ${_gxp})
      list(APPEND _gxp_deps "${INFECTED_SHADER_CACHE_DIR}/${f}")
    endforeach()
    set(SHADER_PACK_FILE "${CMAKE_CURRENT_BINARY_DIR}/shaders.vgxpack")
    add_custom_command(OUTPUT "${SHADER_PACK_FILE}"
      COMMAND python3 "${VITA_TREE}/scripts/pack_shaders.py" "${INFECTED_SHADER_CACHE_DIR}" "${SHADER_PACK_FILE}"
      DEPENDS "${VITA_TREE}/scripts/pack_shaders.py" ${_gxp_deps}
      COMMENT "Packing ${_gxp_count} shaders into VGXPACK1 (${SHADER_PACK_FILE})"
      VERBATIM)
    add_custom_target(shader_pack DEPENDS "${SHADER_PACK_FILE}")
    set(_shader_pack_target shader_pack)
    list(APPEND SHADER_CACHE_FILES FILE "${SHADER_PACK_FILE}" "shader_cache/shaders.vgxpack")
    message(STATUS "shader cache: packing ${_gxp_count} compiled shaders from ${INFECTED_SHADER_CACHE_DIR} into shader_cache/shaders.vgxpack")
  else()
    foreach(f ${_gxp})
      list(APPEND SHADER_CACHE_FILES FILE "${INFECTED_SHADER_CACHE_DIR}/${f}" "shader_cache/${f}")
    endforeach()
    message(STATUS "shader cache: ${_gxp_count} compiled shaders from ${INFECTED_SHADER_CACHE_DIR} go into the VPK")
  endif()
endif()
# The list of shader programs the game draws with (renderer flags, one per line; gl_renderer's prepare_variants()). Shipped as
# shader_cache/variants.txt, it lets a first start compile and link every program while the game boots instead of at the
# first draw that needs it, which was a 40-90 ms stall each, a dozen of them in the first seconds of a mission.
set(_default_shader_variants "${CMAKE_CURRENT_SOURCE_DIR}/shader_variants.txt")
set(INFECTED_SHADER_VARIANTS "${_default_shader_variants}" CACHE FILEPATH "the shader program list to ship (empty: none)")
set(_effective_shader_variants "${INFECTED_SHADER_VARIANTS}")
if(INFECTED_SHADER_CACHE_DIR AND EXISTS "${INFECTED_SHADER_CACHE_DIR}/variants.txt"
   AND INFECTED_SHADER_VARIANTS STREQUAL "${_default_shader_variants}")
  set(_effective_shader_variants "${INFECTED_SHADER_CACHE_DIR}/variants.txt")
endif()
if(_effective_shader_variants AND EXISTS "${_effective_shader_variants}")
  configure_file("${_effective_shader_variants}" "${CMAKE_CURRENT_BINARY_DIR}/shader_variants.txt" COPYONLY)
  list(APPEND SHADER_CACHE_FILES FILE "${CMAKE_CURRENT_BINARY_DIR}/shader_variants.txt" "shader_cache/variants.txt")
  message(STATUS "shader variants: ${_effective_shader_variants} goes into the VPK as shader_cache/variants.txt")
endif()
set(AOT_PROFILE_FILES "")
set(INFECTED_AOT_PROFILE "${CMAKE_CURRENT_SOURCE_DIR}/aot_profile.txt" CACHE FILEPATH "hot-function ordering profile (guest_pc heat; no game code) for INFECTED_AOT_ONLY")
if(INFECTED_AOT_ONLY AND INFECTED_AOT_PROFILE AND EXISTS "${INFECTED_AOT_PROFILE}")
  configure_file("${INFECTED_AOT_PROFILE}" "${CMAKE_CURRENT_BINARY_DIR}/aot_profile.txt" COPYONLY)
  list(APPEND AOT_PROFILE_FILES FILE "${CMAKE_CURRENT_BINARY_DIR}/aot_profile.txt" "aot_profile.txt")
  message(STATUS "aot profile: ${INFECTED_AOT_PROFILE} goes into the VPK as aot_profile.txt")
endif()
set(RETROFLOW_FILES "")
foreach(kind COVERS BACKGROUNDS)
  string(TOLOWER "${kind}" _k)
  if(EXISTS "${RETROFLOW_DIR}/${kind}/Homebrew/${VITA_TITLEID}.png")
    list(APPEND RETROFLOW_FILES FILE "${RETROFLOW_DIR}/${kind}/Homebrew/${VITA_TITLEID}.png" "retroflow/${_k}.png")
  endif()
endforeach()
vita_create_self(infected.self infected UNSAFE)
# The package's own kernel module that lets helper threads use the fourth CPU core (vita/core3; loaded by the application itself).
set(CORE3_MODULE "${CMAKE_CURRENT_BINARY_DIR}/module/infected_core3.skprx")
add_custom_command(OUTPUT "${CORE3_MODULE}"
  COMMAND "${CMAKE_COMMAND}" -E env "VITASDK=$ENV{VITASDK}" "VITA_SYSROOT=${VITA_SYSROOT}" "${VITA_TREE}/core3/build.sh" "${CMAKE_CURRENT_BINARY_DIR}/module"
  DEPENDS "${VITA_TREE}/core3/core3.c" "${VITA_TREE}/core3/exports.yml" "${VITA_TREE}/core3/build.sh"
  COMMENT "infected_core3.skprx"
  VERBATIM)
add_custom_target(core3_module DEPENDS "${CORE3_MODULE}")
vita_create_vpk(infected.vpk "${VITA_TITLEID}" infected.self
  FILE "${CORE3_MODULE}" module/infected_core3.skprx
  VERSION "${VITA_VERSION}"
  NAME "${VITA_APP_NAME}"
  FILE "${LIVEAREA_DIR}/sce_sys/icon0.png" sce_sys/icon0.png
  FILE "${LIVEAREA_DIR}/sce_sys/pic0.png" sce_sys/pic0.png
  FILE "${LIVEAREA_DIR}/sce_sys/livearea/contents/bg.png" sce_sys/livearea/contents/bg.png
  FILE "${LIVEAREA_DIR}/sce_sys/livearea/contents/logo0.png" sce_sys/livearea/contents/logo0.png
  FILE "${LIVEAREA_DIR}/sce_sys/livearea/contents/startup.png" sce_sys/livearea/contents/startup.png
  FILE "${LIVEAREA_DIR}/sce_sys/livearea/contents/template.xml" sce_sys/livearea/contents/template.xml
  ${RETROFLOW_FILES}
  ${SHADER_CACHE_FILES}
  ${AOT_PROFILE_FILES})
add_dependencies(infected.vpk-vpk core3_module)
if(_shader_pack_target)
  add_dependencies(infected.vpk-vpk ${_shader_pack_target})
endif()
