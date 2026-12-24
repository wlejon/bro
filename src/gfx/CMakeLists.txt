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
)
target_include_directories(bro_gfx PUBLIC ${bro_SOURCE_DIR}/src)
