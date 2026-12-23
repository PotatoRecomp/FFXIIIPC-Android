# DXVK-Native for Android: the official sources of one commit, our changes in ../dxvk_patches, and shaders compiled here.
#
# The clone in refs/ is only read. Its files are unpacked into the build folder, where android.patch is applied.

set(FF13_DXVK_SOURCE "${FF13_ROOT}/refs/dxvk-native" CACHE PATH "Clone of https://github.com/Joshua-Ashton/dxvk-native")
set(DXVK_COMMIT "c8dc91fabd00cac11d697ccf07426e798393cd40")  # tag native-1.9.2b
set(PATCHES "${FF13_ROOT}/android/jni/dxvk_patches")
set(SHADER_TOOL "${FF13_ROOT}/tools/build/gen_dxvk_shaders.py")
set(TREE "${CMAKE_CURRENT_BINARY_DIR}/tree")
set(SHADERS "${CMAKE_CURRENT_BINARY_DIR}/shaders")

find_package(Git REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# ---- Unpack and patch, again whenever the commit, the patch or the shader tool changes ----
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PATCHES}/android.patch" "${SHADER_TOOL}")
file(SHA256 "${PATCHES}/android.patch" _patch_hash)
file(SHA256 "${SHADER_TOOL}" _tool_hash)
set(_wanted "${DXVK_COMMIT} ${_patch_hash} ${_tool_hash}")
set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/tree.stamp")
set(_present "")
if(EXISTS "${_stamp}")
    file(READ "${_stamp}" _present)
endif()
if(NOT _present STREQUAL _wanted)
    if(NOT EXISTS "${FF13_DXVK_SOURCE}/src/d3d9")
        message(FATAL_ERROR "Missing DXVK-Native under ${FF13_DXVK_SOURCE}. README.md lists the clone command.")
    endif()
    message(STATUS "dxvk: unpacking ${DXVK_COMMIT} and applying android.patch")
    file(REMOVE_RECURSE "${TREE}" "${SHADERS}")
    file(MAKE_DIRECTORY "${TREE}")
    set(_tar "${CMAKE_CURRENT_BINARY_DIR}/tree.tar")
    # autocrlf off: the same bytes on every PC, whatever the clone looks like.
    execute_process(COMMAND "${GIT_EXECUTABLE}" -c core.autocrlf=false archive -o "${_tar}" ${DXVK_COMMIT} src include
        WORKING_DIRECTORY "${FF13_DXVK_SOURCE}" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xf "${_tar}"
        WORKING_DIRECTORY "${TREE}" COMMAND_ERROR_IS_FATAL ANY)
    # The build folder lies inside our own repository. The ceiling makes git treat it as plain files.
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${CMAKE_CURRENT_BINARY_DIR}"
            "${GIT_EXECUTABLE}" apply --whitespace=nowarn "${PATCHES}/android.patch"
        WORKING_DIRECTORY "${TREE}" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${SHADER_TOOL}" "${TREE}/src" "${SHADERS}" COMMAND_ERROR_IS_FATAL ANY)
    file(WRITE "${SHADERS}/version.h" "#pragma once\n\n#define DXVK_VERSION \"v1.9.2\"\n")
    file(REMOVE "${_tar}")
    file(WRITE "${_stamp}" "${_wanted}")
endif()

# ---- Sources: Direct3D 9 on SDL2, without the files for Windows and VR ----
set(_sources "")
foreach(_dir d3d9 dxso dxvk spirv util vulkan wsi)
    file(GLOB_RECURSE _found RELATIVE "${TREE}/src" "${TREE}/src/${_dir}/*.cpp" "${TREE}/src/${_dir}/*.c")
    list(APPEND _sources ${_found})
endforeach()
list(FILTER _sources EXCLUDE REGEX "win32|openvr|openxr|util_gdi")

# Files we replace as a whole. Each one says at the top what it changes.
set(_replaced
    d3d9/d3d9_fixed_function.cpp        d3d9_fixed_function_mali.cpp
    d3d9/d3d9_format.cpp                d3d9_format_etc2.cpp
    d3d9/d3d9_options.cpp               d3d9_options_custom.cpp
    dxso/dxso_compiler.cpp              dxso_compiler_mali.cpp
    dxso/dxso_util.cpp                  dxso_util_fixed_slots.cpp
    dxvk/dxvk_adapter.cpp               dxvk_adapter_ahb.cpp
    dxvk/dxvk_device.cpp                dxvk_device_cached.cpp
    dxvk/dxvk_format.cpp                dxvk_format_etc2.cpp
    dxvk/dxvk_graphics.cpp              dxvk_graphics_async.cpp
    dxvk/dxvk_instance.cpp              dxvk_instance_custom.cpp
    dxvk/dxvk_memory.cpp                dxvk_memory_reclaim.cpp
    dxvk/dxvk_pipecache.cpp             dxvk_pipecache_custom.cpp
    dxvk/dxvk_renderpass.cpp            dxvk_renderpass_tbdr.cpp
    dxvk/dxvk_state_cache.cpp           dxvk_state_cache_custom.cpp
    dxvk/platform/dxvk_sdl2_exts.cpp    dxvk_sdl2_exts_custom.cpp
    util/log/log.cpp                    dxvk_log_android.cpp
    util/sync/sync_recursive.cpp        sync_recursive_tp.cpp
    vulkan/vulkan_loader.cpp            vulkan_loader_custom.cpp
    vulkan/vulkan_presenter.cpp         vulkan_presenter_lsfg.cpp
    wsi/sdl2/wsi_presenter_sdl2.cpp     wsi_presenter_sdl2_custom.cpp
)
set(_ours dxvk_gpl_cache.cpp dxvk_precompile.cpp)
while(_replaced)
    list(POP_FRONT _replaced _theirs _mine)
    if(NOT _theirs IN_LIST _sources)
        message(FATAL_ERROR "dxvk: ${_theirs} is not part of DXVK, so ${_mine} would replace nothing")
    endif()
    list(REMOVE_ITEM _sources "${_theirs}")
    list(APPEND _ours "${_mine}")
endwhile()
list(TRANSFORM _sources PREPEND "${TREE}/src/")
list(TRANSFORM _ours PREPEND "${PATCHES}/")

add_library(dxvk_d3d9 SHARED ${_sources} ${_ours} "${FF13_ROOT}/runtime/graphics/ff13_shader_scanner.cpp")
target_include_directories(dxvk_d3d9
    PUBLIC
        "${TREE}/include/native/directx"
        "${TREE}/include/native/windows"
        "${TREE}/include/native"
    PRIVATE
        "${SHADERS}"
        "${TREE}/include"
        "${TREE}/src"
        "${TREE}/src/d3d9"
        "${TREE}/src/dxso"
        "${TREE}/src/dxvk"
        "${TREE}/src/util"
        "${TREE}/src/vulkan"
        "${FF13_SDL2_HEADERS}"
        "${PATCHES}"
        "${FF13_ROOT}/android/jni"
        "${FF13_ROOT}/runtime/graphics"
        "${FF13_ROOT}/runtime/platform"
)
target_compile_definitions(dxvk_d3d9 PRIVATE
    DXVK_NATIVE
    DXVK_PLATFORM_LINUX
    DXVK_WSI_SDL2
    NOMINMAX
    _FILE_OFFSET_BITS=64
    _WIN32_WINNT=0xa00
)
target_compile_options(dxvk_d3d9 PRIVATE
    -O2
    -march=${FF13_MARCH}
    -fno-stack-protector
    -Wno-everything
    # libc++ includes less than the library DXVK was written with.
    "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include cstdint -include cstring>"
)
# Calls inside the library go straight to the function instead of through the PLT.
target_link_options(dxvk_d3d9 PRIVATE -Wl,-Bsymbolic-functions)
target_link_libraries(dxvk_d3d9 PRIVATE SDL2 vulkan ff13_gpu_lsfg z log android)
