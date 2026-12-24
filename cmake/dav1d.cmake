# bro_dav1d: the AV1 decoder (BSD-2) from vcpkg, for AVIF stills
# (src/render/avif_av1.cpp) and video (src/video/av1_decoder.cpp). vcpkg's
# dav1d is a meson build with no CMake package: found by header and library.
include_guard(GLOBAL)

find_path(DAV1D_INCLUDE_DIR dav1d/dav1d.h REQUIRED)
find_library(DAV1D_LIBRARY_RELEASE NAMES dav1d libdav1d REQUIRED)
if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    find_library(DAV1D_LIBRARY_DEBUG NAMES dav1d libdav1d
                 PATHS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug/lib" NO_DEFAULT_PATH)
endif()
add_library(bro_dav1d INTERFACE)
target_include_directories(bro_dav1d INTERFACE ${DAV1D_INCLUDE_DIR})
if(DAV1D_LIBRARY_DEBUG)
    target_link_libraries(bro_dav1d INTERFACE optimized ${DAV1D_LIBRARY_RELEASE} debug ${DAV1D_LIBRARY_DEBUG})
else()
    target_link_libraries(bro_dav1d INTERFACE ${DAV1D_LIBRARY_RELEASE})
endif()
