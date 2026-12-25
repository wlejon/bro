# Lottie animations read and drawn (bro.lottie).
add_library(bro_lottie STATIC
    track.cpp
    curve.cpp
    modifiers.cpp
    parse.cpp
    shapes.cpp
    text.cpp
    draw.cpp
    edit.cpp
)

target_include_directories(bro_lottie PUBLIC ${bro_SOURCE_DIR}/src)
target_compile_features(bro_lottie PUBLIC cxx_std_20)
target_link_libraries(bro_lottie PUBLIC bro_gfx bro_util)

if(MSVC)
    target_compile_options(bro_lottie PRIVATE /MP /permissive- /utf-8)
endif()
