# What src/gfx draws beside what Skia draws, over random cases: `bro_gfx_<part>
# <cases> <group> [case]` prints how far apart they are and leaves the worst
# case as a PNG in the working directory (Skia's, ours, the difference).
foreach(part paths scenes texts)
    add_executable(bro_gfx_${part} EXCLUDE_FROM_ALL ${part}.cpp)
    target_include_directories(bro_gfx_${part} PRIVATE ${bro_SOURCE_DIR}/third_party/skia/src)
    target_link_libraries(bro_gfx_${part} PRIVATE bro_gfx_gpu bro_gfx skia broimage::broimage)
    if(MSVC)
        target_compile_options(bro_gfx_${part} PRIVATE /W0)
    else()
        target_compile_options(bro_gfx_${part} PRIVATE -w)
    endif()
endforeach()
