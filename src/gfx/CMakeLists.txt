# --- 2D drawing ---
#
# Paths, paints, clips, layers and filters, written to a display list by a
# Canvas (canvas.h) and drawn from it by the CPU (cpu.h).
add_library(bro_gfx STATIC
    canvas.cpp
    coverage.cpp
    cpu.cpp
    filter.cpp
    filter_run.cpp
    geometry.cpp
    paint.cpp
    path.cpp
    path_flatten.cpp
    path_stroke.cpp
    shade.cpp
    soft.cpp
    font.cpp
    font_color.cpp
    image_file.cpp
)
target_include_directories(bro_gfx PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_gfx PRIVATE skia_harfbuzz broimage::broimage)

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
