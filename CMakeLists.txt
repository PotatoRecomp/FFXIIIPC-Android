cmake_minimum_required(VERSION 3.24)
project(ff13_recomp LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Configurable optimization level for the 64 generated C chunks (~287 MB).
# -O1 keeps bring-up rebuilds fast; switch to -O2 for release/profiling.
set(FF13_LIFTED_OPT "-O1" CACHE STRING "Compiler optimization flag for lifted C chunks")
option(FF13_PGO_GENERATE "Instrument all lifted chunks and runtime with -fprofile-instr-generate" OFF)
set(FF13_PGO_PROFILE "" CACHE FILEPATH "Merged .profdata file for -fprofile-instr-use across all functions")
option(FF13_THINLTO "Enable ThinLTO (-flto=thin) with LTO cache across all functions" OFF)

set(FF13_GENERATED_LIFTED_DIR "${CMAKE_SOURCE_DIR}/generated/lifted" CACHE PATH "Directory containing lifted C chunks")
option(FF13_ABI_CHECK "Log where the running game contradicts tools/recomp/abi_plan.py (chunks from lift.py --abi-check)" OFF)
if(FF13_ABI_CHECK)
    add_compile_definitions(FF13_ABI_CHECK=1)
endif()

if(NOT EXISTS "${FF13_GENERATED_LIFTED_DIR}/ff13_00.c")
    message(FATAL_ERROR
        "Lifted C chunks not found in ${FF13_GENERATED_LIFTED_DIR}. "
        "Run 'python tools/recomp/lift.py' first.")
endif()

# Collect the 64 generated C chunks plus dispatch table and IAT metadata.
set(FF13_LIFTED_SOURCES
    "${FF13_GENERATED_LIFTED_DIR}/ff13_table.c"
    "${FF13_GENERATED_LIFTED_DIR}/ff13_iat.c"
    "${FF13_GENERATED_LIFTED_DIR}/bink2_lifted.c"
    "${FF13_GENERATED_LIFTED_DIR}/bink2_table.c"
    "${FF13_GENERATED_LIFTED_DIR}/bink2_iat.c"
)
foreach(idx RANGE 0 63)
    if(idx LESS 10)
        set(chunk_name "ff13_0${idx}.c")
    else()
        set(chunk_name "ff13_${idx}.c")
    endif()
    list(APPEND FF13_LIFTED_SOURCES "${FF13_GENERATED_LIFTED_DIR}/${chunk_name}")
endforeach()

# Limit parallel compilation of the 64 huge generated C chunks to prevent LLVM OOM.
set(FF13_LIFTED_JOBS "3" CACHE STRING "Max parallel compile jobs for generated lifted chunks")
set_property(GLOBAL PROPERTY JOB_POOLS lifted_pool=${FF13_LIFTED_JOBS})

add_library(ff13_lifted STATIC ${FF13_LIFTED_SOURCES})
set_target_properties(ff13_lifted PROPERTIES JOB_POOL_COMPILE lifted_pool)
target_include_directories(ff13_lifted PUBLIC
    "${CMAKE_SOURCE_DIR}/runtime/cpu"
    "${FF13_GENERATED_LIFTED_DIR}"
)

if(MSVC)
    # Expects clang-cl on Windows x64 (required for __attribute__ and __atomic_* in x86.h / lift_prelude.h).
    # Disable debug info (/Z7 /Zi) on generated chunks to avoid excessive LLVM memory usage.
    target_compile_options(ff13_lifted PRIVATE
        /clang:-g0
        /clang:${FF13_LIFTED_OPT}
        /W0
        -Wno-unused-label
        -Wno-unused-variable
        -Wno-unused-but-set-variable
        -Wno-parentheses-equality
        -Wno-constant-conversion
        -Wno-shift-count-overflow
        -Wno-tautological-compare
    )
else()
    target_compile_options(ff13_lifted PRIVATE
        -g0
        ${FF13_LIFTED_OPT}
        -w
    )
endif()

# Portable host/Android runtime library.
set(FF13_RUNTIME_SOURCES
    runtime/cpu/fpu.c
    runtime/loader/sha256.c
    runtime/loader/mem.c
    runtime/loader/dispatch.c
    runtime/loader/loader.c
    runtime/loader/crt_overrides.c
    runtime/loader/frame_skip.c
    runtime/loader/xrc_crt_zlib_overrides.c
    runtime/loader/xrc_bvh_simd_overrides.c
    runtime/cheats/ff13_cheats.c
    runtime/cheats/rt_accessories.c
    runtime/mods/rt_mods_gate.c
    runtime/mods/rt_mods_files.c
    runtime/mods/rt_mods_code.c
    runtime/mods/rt_mods_x86.c
    runtime/loader/main.c
    runtime/win32/kernel32.c
    runtime/win32/user32.c
    runtime/win32/gdi32.c
    runtime/win32/winmm.c
    runtime/win32/misc_win32.c
    runtime/com/ole.c
    runtime/com/xaudio2.c
    runtime/middleware/bink2.c
    runtime/middleware/sgw.c
    runtime/graphics/d3d9_bridge.cpp
    runtime/graphics/widescreen.c
    runtime/graphics/wide_draw.c
    runtime/graphics/d3d9_bridge_gen.cpp
    runtime/graphics/d3dx9.cpp
    runtime/graphics/ff13_shader_scanner.cpp
    runtime/input/dinput8.c
)

if(WIN32)
    list(APPEND FF13_RUNTIME_SOURCES runtime/loader/diag_win.c)
endif()

add_library(ff13_runtime STATIC ${FF13_RUNTIME_SOURCES})
target_include_directories(ff13_runtime PUBLIC
    "${CMAKE_SOURCE_DIR}/runtime"
    "${CMAKE_SOURCE_DIR}/runtime/cpu"
    "${CMAKE_SOURCE_DIR}/runtime/loader"
    "${CMAKE_SOURCE_DIR}/runtime/cheats"
    "${CMAKE_SOURCE_DIR}/runtime/mods"
    "${FF13_GENERATED_LIFTED_DIR}"
)

if(MSVC)
    target_compile_definitions(ff13_runtime PRIVATE
        _CRT_SECURE_NO_WARNINGS
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
    target_compile_options(ff13_runtime PRIVATE
        /Z7
        /W3
        /clang:-O2
        -Wno-unused-parameter
        -Wno-unused-function
    )
else()
    target_compile_options(ff13_runtime PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
endif()

if(WIN32)
    add_executable(ff13_host runtime/loader/entry_win.c)
    target_include_directories(ff13_host PRIVATE
        "${CMAKE_SOURCE_DIR}/runtime/loader"
    )
    target_link_libraries(ff13_host PRIVATE
        ff13_runtime
        ff13_lifted
        d3d9
        dbghelp
        winmm
        user32
        gdi32
        advapi32
        shell32
    )
    target_link_options(ff13_host PRIVATE
        /DEBUG
        /STACK:8388608
    )
endif()

# ---- PGO (Profile-Guided Optimization) + ThinLTO across all 64 lifted chunks & runtime ----
function(ff13_apply_pgo_lto tgt)
    if(MSVC)
        if(FF13_PGO_GENERATE)
            target_compile_definitions(${tgt} PRIVATE FF13_PGO_GENERATE=1)
            target_compile_options(${tgt} PRIVATE /clang:-fprofile-instr-generate)
        elseif(FF13_PGO_PROFILE AND EXISTS "${FF13_PGO_PROFILE}")
            target_compile_options(${tgt} PRIVATE
                "/clang:-fprofile-instr-use=${FF13_PGO_PROFILE}"
                /clang:-Wno-profile-instr-unprofiled
                /clang:-Wno-profile-instr-out-of-date
            )
        endif()
        if(FF13_THINLTO)
            target_compile_options(${tgt} PRIVATE
                /clang:-flto=thin
                /clang:-ffunction-sections
                /clang:-fdata-sections
            )
        endif()
    else()
        if(FF13_PGO_GENERATE)
            target_compile_definitions(${tgt} PRIVATE FF13_PGO_GENERATE=1)
            target_compile_options(${tgt} PRIVATE -fprofile-instr-generate)
        elseif(FF13_PGO_PROFILE AND EXISTS "${FF13_PGO_PROFILE}")
            target_compile_options(${tgt} PRIVATE
                "-fprofile-instr-use=${FF13_PGO_PROFILE}"
                -Wno-profile-instr-unprofiled
                -Wno-profile-instr-out-of-date
            )
        endif()
        if(FF13_THINLTO)
            target_compile_options(${tgt} PRIVATE
                -flto=thin
                -ffunction-sections
                -fdata-sections
            )
        endif()
    endif()
endfunction()

ff13_apply_pgo_lto(ff13_lifted)
ff13_apply_pgo_lto(ff13_runtime)
if(TARGET ff13_host)
    ff13_apply_pgo_lto(ff13_host)
    if(MSVC AND FF13_PGO_GENERATE)
        execute_process(
            COMMAND "${CMAKE_C_COMPILER}" /clang:--print-resource-dir
            OUTPUT_VARIABLE _ff13_clang_res
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        set(_ff13_prof_lib "${_ff13_clang_res}/lib/windows/clang_rt.profile-x86_64.lib")
        if(EXISTS "${_ff13_prof_lib}")
            target_link_libraries(ff13_host PRIVATE "${_ff13_prof_lib}")
        else()
            message(FATAL_ERROR "clang_rt.profile-x86_64.lib not found at ${_ff13_prof_lib}")
        endif()
    endif()
    if(MSVC AND FF13_THINLTO)
        set(_ff13_win_lto_cache "${CMAKE_BINARY_DIR}/thinlto-cache")
        file(MAKE_DIRECTORY "${_ff13_win_lto_cache}")
        target_link_options(ff13_host PRIVATE
            "/lldltocache:${_ff13_win_lto_cache}"
            /opt:lldltojobs=4
            /OPT:REF
            /OPT:ICF
            /mllvm:-hot-cold-split=true
        )
    endif()
endif()
