# BULLY: Android-only LSFG Vulkan framegen + DXBC extractor (from lsfg-vk-android b55b182, MIT).
if (NOT ANDROID)
    return()
endif ()

set(VOLK_STATIC_DEFINES "VK_USE_PLATFORM_ANDROID_KHR" CACHE STRING "" FORCE)
set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
set(VOLK_INSTALL OFF CACHE BOOL "" FORCE)

add_subdirectory(thirdparty/volk EXCLUDE_FROM_ALL)
add_subdirectory(thirdparty/dxbc EXCLUDE_FROM_ALL)
add_subdirectory(thirdparty/pe-parse/pe-parser-library EXCLUDE_FROM_ALL)
add_subdirectory(framegen EXCLUDE_FROM_ALL)

foreach (_lsfg_tgt volk dxbc pe-parse lsfg-vk-framegen)
    if (TARGET ${_lsfg_tgt})
        target_compile_options(${_lsfg_tgt} PRIVATE -fPIC -Wno-deprecated-declarations -Wno-unused-template)
    endif ()
endforeach ()

add_library(aurora_lsfg_extract STATIC
        extract/src/extract/extract.cpp
        extract/src/extract/trans.cpp
)
set_target_properties(aurora_lsfg_extract PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        FOLDER "aurora"
)
target_include_directories(aurora_lsfg_extract PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/extract/include
)
target_compile_options(aurora_lsfg_extract PRIVATE -fPIC -Wno-deprecated-declarations)
target_link_libraries(aurora_lsfg_extract PRIVATE pe-parse dxbc)

target_link_libraries(lsfg-vk-framegen PRIVATE log)

add_library(aurora_lsfgvk INTERFACE)
target_link_libraries(aurora_lsfgvk INTERFACE lsfg-vk-framegen aurora_lsfg_extract volk)
