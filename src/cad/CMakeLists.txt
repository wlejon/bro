# Solids for making things: exact faces and edges, sketches, checks, files,
# drawings and slicing (bro.cad).
add_library(bro_cad STATIC
    nurbs.cpp
    surface.cpp
    body.cpp
    body_mesh.cpp
    combine.cpp
    build.cpp
    build_sweep.cpp
    build_fold.cpp
    blend.cpp
    blend_roll.cpp
    tweak.cpp
    tree.cpp
    mass.cpp
    check.cpp
    sketch.cpp
    outline.cpp
    files.cpp
    step_write.cpp
    step_read.cpp
    dxf_read.cpp
    drawing.cpp
    infill.cpp
    slice.cpp
)

target_include_directories(bro_cad PUBLIC ${bro_SOURCE_DIR}/src)
target_compile_features(bro_cad PUBLIC cxx_std_20)
target_link_libraries(bro_cad PUBLIC bro_geo bro_util)
# manifold comes with bromesh, whose booleans are the same library's. Without it
# bro.cad builds, and says so when it is asked for a solid.
if(TARGET manifold_lib)
    target_link_libraries(bro_cad PRIVATE manifold_lib)
    target_compile_definitions(bro_cad PRIVATE BRO_CAD_MANIFOLD=1)
else()
    message(STATUS "bro: no manifold, so bro.cad makes no solids")
endif()

if(MSVC)
    target_compile_options(bro_cad PRIVATE /MP /permissive- /utf-8)
endif()
