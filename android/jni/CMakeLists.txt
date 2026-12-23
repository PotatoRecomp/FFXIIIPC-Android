cmake_minimum_required(VERSION 3.22)
project(ff13_recomp_android C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Cap parallel compilation of huge lifted C chunks to avoid OOM.
set(FF13_LIFTED_JOBS 3 CACHE STRING "Parallel compile jobs for lifted C chunks")
set_property(GLOBAL APPEND PROPERTY JOB_POOLS lifted_pool=${FF13_LIFTED_JOBS})

set(FF13_LIFTED_OPT "-O2" CACHE STRING "Optimization level for lifted ARM64 C chunks")
option(FF13_PGO_GENERATE "Instrument all lifted ARM64 chunks and runtime with -fprofile-instr-generate" OFF)
set(FF13_PGO_PROFILE "" CACHE FILEPATH "Merged .profdata file for -fprofile-instr-use across all functions")
option(FF13_THINLTO "Enable ThinLTO (-flto=thin) with LTO cache across all lifted chunks and runtime" OFF)

# armv8.2-a is about 2.4% faster on the CPU, armv8-a also runs on Cortex-A53/A57/A72/A73-only phones.
set(FF13_MARCH "armv8.2-a" CACHE STRING "ARM architecture baseline (armv8.2-a or armv8-a)")

get_filename_component(FF13_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(FF13_LIFTED_DIR "${FF13_ROOT}/generated/lifted" CACHE PATH "Directory containing lifted C chunks")
option(FF13_ABI_CHECK "Log where the running game contradicts tools/recomp/abi_plan.py (chunks from lift.py --abi-check)" OFF)
if(FF13_ABI_CHECK)
    add_compile_definitions(FF13_ABI_CHECK=1)
endif()
set(FF13_REFS_SKYRIM "${FF13_ROOT}/refs/Skyrim_Android" CACHE PATH "Read-only Skyrim_Android reference directory")

if(NOT EXISTS "${FF13_LIFTED_DIR}/ff13_table.c")
    message(FATAL_ERROR "Missing ${FF13_LIFTED_DIR}/ff13_table.c. Run python tools/recomp/lift.py first.")
endif()
if(NOT EXISTS "${FF13_REFS_SKYRIM}/android/app/jni/dxvk/CMakeLists.txt")
    message(FATAL_ERROR "Missing DXVK-Native CMakeLists under ${FF13_REFS_SKYRIM}/android/app/jni/dxvk.")
endif()

# ---- Third-party Android native dependencies (out-of-tree build; refs/ stays read-only) ----
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${FF13_REFS_SKYRIM}/android/app/jni/SDL2" "${CMAKE_BINARY_DIR}/deps/SDL2")
add_subdirectory("${FF13_REFS_SKYRIM}/android/app/jni/dxvk" "${CMAKE_BINARY_DIR}/deps/dxvk")

# Custom Vulkan GPU driver loader (libadrenotools + hook shared libraries)
set(BUILD_SHARED_LIBS OFF)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/libadrenotools" "${CMAKE_BINARY_DIR}/deps/libadrenotools")

# Vulkan Lossless Frame Generation (lsfg-vk-android: framegen + DXBC extractor + volk)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/lsfgvk" "${CMAKE_BINARY_DIR}/deps/lsfgvk")

# Compile ff13_gpu_driver.cpp and ff13_lsfg.cpp into an isolated SHARED library (libff13_gpu_lsfg.so)
# with -Wl,-Bsymbolic and --exclude-libs,ALL so lsfgvk's newer dxbc (dxvk::SpirvModule) and volk
# stay 100% encapsulated and never collide with DXVK-Native 1.9.2b in libdxvk_d3d9.so.
add_library(ff13_gpu_lsfg SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/ff13_gpu_driver.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ff13_fsr.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ff13_lsfg.cpp"
)
target_include_directories(ff13_gpu_lsfg PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libadrenotools/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libadrenotools/lib/linkernsbypass"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lsfgvk/framegen/public"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lsfgvk/extract/include"
)
target_compile_options(ff13_gpu_lsfg PRIVATE
    -O2
    -march=${FF13_MARCH}
    -fPIC
    -fexceptions
    -Wno-deprecated-declarations
)
target_link_options(ff13_gpu_lsfg PRIVATE
    -Wl,-Bsymbolic
    -Wl,--exclude-libs,ALL
)
target_link_libraries(ff13_gpu_lsfg PRIVATE adrenotools lsfg-vk-framegen aurora_lsfg_extract volk log android)

# Apply out-of-tree DXVK patches (refs/ stays read-only):
#   - dxvk_instance_custom.cpp: dynamic Vulkan 1.1..1.3 API negotiation via unified loader
#   - dxvk_sdl2_exts_custom.cpp: Android WSI instance extensions without duplicate SDL2 libvulkan
#   - dxvk_log_android.cpp: route DXVK logs to Android logcat + DXVK_LOG_PATH
#   - dxvk_device_cached.cpp: 128-entry LRU VkFramebuffer cache
#   - dxvk_adapter_ahb.cpp: AHB + TBDR load_store_op_none + ETC2 + Mali Stock Vulkan quirks
#   - dxvk_format_etc2.cpp + d3d9_format_etc2.cpp: hardware ETC2/EAC block format tables
#   - dxvk_renderpass_tbdr.cpp: TBDR read-only depth STORE_OP_NONE & stencil DONT_CARE
#   - dxso_util_fixed_slots.cpp: fixed VS -> PS locations so pre-compile and game SPIR-V match
#   - dxvk_graphics_async.cpp: asynchronous background VkPipeline compilation
#   - vulkan_loader_custom.cpp: unified custom/system Vulkan loader
#   - vulkan_presenter_lsfg.cpp: hook swapchain present for Vulkan LSFG + FSR 1.0
#   - wsi_presenter_sdl2_custom.cpp: create VkSurfaceKHR directly via DXVK's active vki
#   - sync_recursive_tp.cpp: D3D9 device lock without an emulated TLS lookup
get_target_property(DXVK_D3D9_SRCS dxvk_d3d9 SOURCES)
list(REMOVE_ITEM DXVK_D3D9_SRCS
    "src/d3d9/d3d9_fixed_function.cpp"
    "src/d3d9/d3d9_format.cpp"
    "src/d3d9/d3d9_options.cpp"
    "src/dxso/dxso_compiler.cpp"
    "src/dxso/dxso_util.cpp"
    "src/dxvk/dxvk_device.cpp"
    "src/dxvk/dxvk_adapter.cpp"
    "src/dxvk/dxvk_format.cpp"
    "src/dxvk/dxvk_instance.cpp"
    "src/dxvk/dxvk_renderpass.cpp"
    "src/dxvk/dxvk_graphics.cpp"
    "src/dxvk/dxvk_memory.cpp"
    "src/dxvk/dxvk_pipecache.cpp"
    "src/dxvk/dxvk_state_cache.cpp"
    "src/dxvk/platform/dxvk_sdl2_exts.cpp"
    "src/util/log/log.cpp"
    "src/util/sync/sync_recursive.cpp"
    "src/vulkan/vulkan_loader.cpp"
    "src/vulkan/vulkan_presenter.cpp"
    "src/wsi/sdl2/wsi_presenter_sdl2.cpp"
)
list(APPEND DXVK_D3D9_SRCS
    "${FF13_ROOT}/android/jni/dxvk_patches/d3d9_fixed_function_mali.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/d3d9_format_etc2.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/d3d9_options_custom.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxso_compiler_mali.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxso_util_fixed_slots.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_device_cached.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_adapter_ahb.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_format_etc2.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_instance_custom.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_renderpass_tbdr.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_gpl_cache.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_graphics_async.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_memory_reclaim.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_pipecache_custom.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_precompile.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_state_cache_custom.cpp"
    "${FF13_ROOT}/runtime/graphics/ff13_shader_scanner.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_sdl2_exts_custom.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/dxvk_log_android.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/sync_recursive_tp.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/vulkan_loader_custom.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/vulkan_presenter_lsfg.cpp"
    "${FF13_ROOT}/android/jni/dxvk_patches/wsi_presenter_sdl2_custom.cpp"
)
set_target_properties(dxvk_d3d9 PROPERTIES SOURCES "${DXVK_D3D9_SRCS}")
target_include_directories(dxvk_d3d9 PRIVATE
    "${FF13_REFS_SKYRIM}/android/app/jni/dxvk/src"
    "${FF13_REFS_SKYRIM}/android/app/jni/dxvk/src/dxvk"
    "${FF13_REFS_SKYRIM}/android/app/jni/dxvk/src/vulkan"
    "${FF13_ROOT}/android/jni"
    "${FF13_ROOT}/runtime/graphics"
    "${FF13_ROOT}/runtime/platform"
)
target_compile_options(dxvk_d3d9 PRIVATE -march=${FF13_MARCH} -fno-stack-protector)
# Calls inside the library go straight to the function instead of through the PLT.
target_link_options(dxvk_d3d9 PRIVATE -Wl,-Bsymbolic-functions)
target_link_libraries(dxvk_d3d9 PRIVATE ff13_gpu_lsfg z log android)

# ---- Lifted x86-32 -> ARM64 C chunks ----
file(GLOB FF13_LIFTED_CHUNKS CONFIGURE_DEPENDS "${FF13_LIFTED_DIR}/ff13_[0-9][0-9].c")
list(SORT FF13_LIFTED_CHUNKS)
list(LENGTH FF13_LIFTED_CHUNKS FF13_LIFTED_CHUNK_COUNT)
if(FF13_LIFTED_CHUNK_COUNT EQUAL 0)
    message(FATAL_ERROR "No lifted chunk files (ff13_00.c..ff13_63.c) found in ${FF13_LIFTED_DIR}.")
endif()
message(STATUS "ff13_recomp_android: found ${FF13_LIFTED_CHUNK_COUNT} lifted C chunks")

add_library(ff13_lifted OBJECT
    ${FF13_LIFTED_CHUNKS}
    "${FF13_LIFTED_DIR}/ff13_table.c"
    "${FF13_LIFTED_DIR}/ff13_iat.c"
    "${FF13_LIFTED_DIR}/bink2_lifted.c"
    "${FF13_LIFTED_DIR}/bink2_table.c"
    "${FF13_LIFTED_DIR}/bink2_iat.c"
)
set_property(TARGET ff13_lifted PROPERTY JOB_POOL_COMPILE lifted_pool)
target_include_directories(ff13_lifted PRIVATE
    "${FF13_ROOT}/runtime/cpu"
    "${FF13_LIFTED_DIR}"
)
target_compile_options(ff13_lifted PRIVATE
    ${FF13_LIFTED_OPT}
    -march=${FF13_MARCH}
    -g0
    -fno-strict-aliasing
    -fwrapv
    -fsigned-char
    -fno-semantic-interposition
    -fno-stack-protector
    -fomit-frame-pointer
    -fvisibility=hidden
    -fPIC
    -Wno-everything
)

# ---- Portable HLE runtime + DXVK-Native D3D9 bridge + SDL2/AAudio platform ----
add_library(main SHARED
    "${FF13_ROOT}/runtime/cpu/fpu.c"
    "${FF13_ROOT}/runtime/loader/sha256.c"
    "${FF13_ROOT}/runtime/loader/mem.c"
    "${FF13_ROOT}/runtime/loader/loader.c"
    "${FF13_ROOT}/runtime/loader/dispatch.c"
    "${FF13_ROOT}/runtime/loader/diag_posix.c"
    "${FF13_ROOT}/runtime/loader/crt_overrides.c"
    "${FF13_ROOT}/runtime/loader/xrc_crt_zlib_overrides.c"
    "${FF13_ROOT}/runtime/loader/xrc_bvh_simd_overrides.c"
    "${FF13_ROOT}/runtime/cheats/ff13_cheats.c"
    "${FF13_ROOT}/runtime/loader/main.c"
    "${FF13_ROOT}/runtime/loader/entry_android.c"
    "${FF13_ROOT}/runtime/platform/platform_sdl.c"
    "${FF13_ROOT}/runtime/win32/kernel32.c"
    "${FF13_ROOT}/runtime/win32/user32.c"
    "${FF13_ROOT}/runtime/win32/gdi32.c"
    "${FF13_ROOT}/runtime/win32/winmm.c"
    "${FF13_ROOT}/runtime/win32/misc_win32.c"
    "${FF13_ROOT}/runtime/com/ole.c"
    "${FF13_ROOT}/runtime/com/xaudio2.c"
    "${FF13_ROOT}/runtime/middleware/bink2.c"
    "${FF13_ROOT}/runtime/middleware/sgw.c"
    "${FF13_ROOT}/runtime/graphics/d3d9_bridge.cpp"
    "${FF13_ROOT}/runtime/graphics/d3d9_bridge_gen.cpp"
    "${FF13_ROOT}/runtime/graphics/d3dx9.cpp"
    "${FF13_ROOT}/runtime/input/dinput8.c"
    $<TARGET_OBJECTS:ff13_lifted>
)

target_include_directories(main PRIVATE
    "${FF13_ROOT}/runtime/cpu"
    "${FF13_ROOT}/runtime/loader"
    "${FF13_ROOT}/runtime/cheats"
    "${FF13_ROOT}/runtime/graphics"
    "${FF13_ROOT}/runtime/platform"
    "${FF13_LIFTED_DIR}"
    "${FF13_REFS_SKYRIM}/android/app/jni/sdlinc"
    "${FF13_REFS_SKYRIM}/android/app/jni/dxvk/include/native/directx"
    "${FF13_REFS_SKYRIM}/android/app/jni/dxvk/include/native/windows"
    "${FF13_REFS_SKYRIM}/android/app/jni/dxvk/include/native"
)

target_compile_definitions(main PRIVATE
    DXVK_NATIVE
    FF13_USE_SDL2
    _FILE_OFFSET_BITS=64
)

target_compile_options(main PRIVATE
    -O3
    -march=${FF13_MARCH}
    -fno-strict-aliasing
    -fwrapv
    -fsigned-char
    -fno-semantic-interposition
    -fno-stack-protector
    -fomit-frame-pointer
    -fPIC
    -Wno-deprecated-declarations
    -Wno-unused-parameter
    -Wno-missing-field-initializers
)

target_link_options(main PRIVATE
    -Wl,-Bsymbolic
)

# ---- PGO (Profile-Guided Optimization) + ThinLTO across all 64 ARM64 lifted chunks & runtime ----
if(FF13_PGO_GENERATE)
    target_compile_definitions(ff13_lifted PRIVATE FF13_PGO_GENERATE=1)
    target_compile_definitions(main PRIVATE FF13_PGO_GENERATE=1)
    target_compile_options(ff13_lifted PRIVATE -fprofile-instr-generate)
    target_compile_options(main PRIVATE -fprofile-instr-generate)
    target_link_options(main PRIVATE -fprofile-instr-generate)
elseif(FF13_PGO_PROFILE AND EXISTS "${FF13_PGO_PROFILE}")
    message(STATUS "ff13_recomp_android: applying PGO profile ${FF13_PGO_PROFILE}")
    foreach(_pgo_tgt ff13_lifted main)
        target_compile_options(${_pgo_tgt} PRIVATE
            "-fprofile-instr-use=${FF13_PGO_PROFILE}"
            -Wno-profile-instr-unprofiled
        )
        if(_pgo_tgt STREQUAL "ff13_lifted")
            # clang drops the profile of a function whose statement structure changed. For generated code that means
            # lift.py/lift_opt.py changed it: keep the structure, or record a new profile.
            target_compile_options(${_pgo_tgt} PRIVATE -Werror=profile-instr-out-of-date)
        else()
            target_compile_options(${_pgo_tgt} PRIVATE -Wno-profile-instr-out-of-date)
        endif()
        get_target_property(_pgo_srcs ${_pgo_tgt} SOURCES)
        foreach(_pgo_src ${_pgo_srcs})
            if(NOT _pgo_src MATCHES "^\\$<")
                set_property(SOURCE "${_pgo_src}" TARGET_DIRECTORY ${_pgo_tgt}
                    APPEND PROPERTY OBJECT_DEPENDS "${FF13_PGO_PROFILE}")
            endif()
        endforeach()
    endforeach()
    target_link_options(main PRIVATE "-fprofile-instr-use=${FF13_PGO_PROFILE}")
endif()

if(FF13_THINLTO)
    set(_ff13_android_lto_cache "${CMAKE_BINARY_DIR}/thinlto-cache")
    file(MAKE_DIRECTORY "${_ff13_android_lto_cache}")
    foreach(_lto_tgt ff13_lifted main)
        target_compile_options(${_lto_tgt} PRIVATE
            -flto=thin
            -ffunction-sections
            -fdata-sections
        )
    endforeach()
    # Note: do NOT pass -fsplit-machine-functions on NDK r28c (Clang 19 omits CFI on .cold fragments);
    # use IR-level -mllvm,-hot-cold-split=true at ThinLTO link time instead.
    target_link_options(main PRIVATE
        -flto=thin
        "LINKER:--thinlto-cache-dir=${_ff13_android_lto_cache}"
        "LINKER:--thinlto-jobs=4"
        "LINKER:--gc-sections"
        "LINKER:--call-graph-profile-sort=cdsort"
        "LINKER:-mllvm,-hot-cold-split=true"
    )
endif()

target_link_libraries(main PRIVATE
    SDL2
    ff13_gpu_lsfg
    dxvk_d3d9
    z
    m
    dl
    log
    android
)
