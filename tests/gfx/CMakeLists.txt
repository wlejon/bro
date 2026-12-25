# bro_gfx_test [cases] [group] [case]: random drawings by src/gfx's GPU half and
# by its CPU half, which are to be the same picture. The group `wide` is those on
# half floats and in other spaces than sRGB.
add_executable(bro_gfx_test gpu_and_cpu.cpp wide.cpp)
target_link_libraries(bro_gfx_test PRIVATE bro_gfx_gpu bro_gfx broimage::broimage)

# What a shape covers of each pixel beside its area measured.
add_executable(bro_coverage_test exact_area.cpp)
target_link_libraries(bro_coverage_test PRIVATE bro_gfx)

# bro_woff_test [font.ttf]...: fonts packed as WOFF2 and unpacked again.
add_executable(bro_woff_test woff.cpp)
target_link_libraries(bro_woff_test PRIVATE bro_gfx brokit_compress)
target_compile_definitions(bro_woff_test PRIVATE
    BRO_WOFF_TEST_FONT="${bro_SOURCE_DIR}/tests/style/font_face_app/ui/fonts/Inter-Regular.ttf")
