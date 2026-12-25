# --- 2D drawing ---
#
# Paths, paints, clips, layers and filters, written to a display list by a
# Canvas (canvas.h) and drawn from it by the CPU (cpu.h) or the GPU (gpu.h, bro_gfx_gpu).
add_library(bro_gfx STATIC
    canvas.cpp
    color_fills.cpp
    color_space.cpp
    coverage.cpp
    cpu.cpp
    cpu_wide.cpp
    filter.cpp
    filter_run.cpp
    geometry.cpp
    paint.cpp
    path.cpp
    path_flatten.cpp
    path_stroke.cpp
    png_deep.cpp
    shade.cpp
    soft.cpp
    font.cpp
    font_adjusted.cpp
    font_color.cpp
    image_file.cpp
    woff.cpp
    woff_pack.cpp
)
target_include_directories(bro_gfx PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_gfx PRIVATE bro_harfbuzz broimage::broimage bro_util brokit_compress)

# The system's fonts.
if(WIN32)
    target_sources(bro_gfx PRIVATE font_dwrite.cpp)
    target_link_libraries(bro_gfx PUBLIC dwrite)
elseif(APPLE)
    target_sources(bro_gfx PRIVATE font_coretext.cpp)
    target_link_libraries(bro_gfx PUBLIC "-framework CoreText" "-framework CoreGraphics" "-framework CoreFoundation")
elseif(UNIX)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(BRO_FREETYPE REQUIRED IMPORTED_TARGET freetype2)
    pkg_check_modules(BRO_FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
    target_sources(bro_gfx PRIVATE font_freetype.cpp)
    target_link_libraries(bro_gfx PRIVATE PkgConfig::BRO_FREETYPE PkgConfig::BRO_FONTCONFIG)
endif()

# --- Drawn by the GPU ---
find_package(Vulkan REQUIRED)
set(GFX_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_bk")
file(MAKE_DIRECTORY "${GFX_GEN_DIR}")
set(GFX_BK_HEADERS "")
foreach(_pair "color:kBkColorSrc" "draw:kBkDrawSrc" "filter:kBkFilterSrc" "smaller:kBkSmallerSrc" "video:kBkVideoSrc")
    string(REPLACE ":" ";" _pair "${_pair}")
    list(GET _pair 0 _bk)
    list(GET _pair 1 _var)
    set(_in "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_bk}.bk")
    set(_out "${GFX_GEN_DIR}/${_bk}.bk.src.h")
    add_custom_command(
        OUTPUT  "${_out}"
        COMMAND ${CMAKE_COMMAND} -DINPUT="${_in}" -DOUTPUT="${_out}" -DVAR_NAME="${_var}"
                -P "${bro_SOURCE_DIR}/cmake/embed_js.cmake"
        DEPENDS "${_in}" "${bro_SOURCE_DIR}/cmake/embed_js.cmake"
        COMMENT "Embedding gfx/shaders/${_bk}.bk"
    )
    list(APPEND GFX_BK_HEADERS "${_out}")
endforeach()
add_library(bro_gfx_gpu STATIC
    gpu.cpp
    gpu_compile.cpp
    gpu_filter.cpp
    gpu_textures.cpp
    gpu_upload.cpp
    gpu_wide.cpp
    ${GFX_BK_HEADERS}
)
target_include_directories(bro_gfx_gpu PRIVATE ${GFX_GEN_DIR})
target_link_libraries(bro_gfx_gpu PUBLIC bro_gfx bro_vulkan Vulkan::Vulkan PRIVATE bro_util)
